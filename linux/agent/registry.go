package main

// Images in registries, Docker Hub's by default: a reference names one, and the agent finds its manifest for this
// guest's architecture and fetches its configuration and layers, as `docker pull` does. Registries are reached over
// HTTPS, through the host like every connection Linux makes; one written with http:// is reached without TLS.

import (
	"context"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"hash"
	"io"
	"net/http"
	"net/url"
	"regexp"
	"runtime"
	"strings"
	"time"
)

const (
	dockerHub     = "docker.io"
	dockerHubHost = "registry-1.docker.io"

	// The most a manifest or an image's configuration may be.
	mostManifest = 4 << 20

	// How long a registry has to start answering, and a connection to one stays open with nothing asked on it.
	registryTimeout = 30 * time.Second
	registryIdle    = 5 * time.Second
)

var (
	repositoryPattern = regexp.MustCompile(`^[a-z0-9]+(?:(?:[._]|__|-+)[a-z0-9]+)*(?:/[a-z0-9]+(?:(?:[._]|__|-+)[a-z0-9]+)*)*$`)
	tagPattern        = regexp.MustCompile(`^[A-Za-z0-9_][A-Za-z0-9_.-]{0,127}$`)
	digestPattern     = regexp.MustCompile(`^sha256:[0-9a-f]{64}$`)
)

// An image's name: where it is, which repository, and the tag or digest that picks the image.
type reference struct {
	insecure   bool
	registry   string
	repository string
	tag        string
	digest     string
}

// parseReference reads a name as Docker does: [http://][registry/]repository[:tag][@digest], with Docker Hub's
// official images under library/ and the tag latest by default.
func parseReference(text string) (reference, error) {
	var r reference
	rest, insecure := strings.CutPrefix(text, "http://")
	r.insecure = insecure
	if before, digest, found := strings.Cut(rest, "@"); found {
		r.digest, rest = digest, before
		if !digestPattern.MatchString(digest) {
			return r, fmt.Errorf("%s is not an image name", text)
		}
	}
	if slash := strings.LastIndex(rest, "/"); strings.LastIndex(rest, ":") > slash {
		colon := strings.LastIndex(rest, ":")
		r.tag, rest = rest[colon+1:], rest[:colon]
	}
	if first, remainder, found := strings.Cut(rest, "/"); found &&
		(strings.ContainsAny(first, ".:") || first == "localhost") {
		r.registry, rest = first, remainder
	} else if insecure {
		return r, fmt.Errorf("%s is not an image name", text)
	} else {
		r.registry = dockerHub
	}
	if r.registry == dockerHub && !strings.Contains(rest, "/") {
		rest = "library/" + rest
	}
	r.repository = rest
	if r.tag == "" && r.digest == "" {
		r.tag = "latest"
	}
	if !repositoryPattern.MatchString(r.repository) || (r.tag != "" && !tagPattern.MatchString(r.tag)) {
		return r, fmt.Errorf("%s is not an image name", text)
	}
	return r, nil
}

// key names the reference as a path: its registry, repository and tag or digest, each a directory.
func (r reference) key() string {
	picked := r.tag
	if r.digest != "" {
		picked = strings.Replace(r.digest, ":", "-", 1)
	}
	scheme := ""
	if r.insecure {
		scheme = "http-"
	}
	return scheme + r.registry + "/" + r.repository + "/" + picked
}

// String gives the reference in full.
func (r reference) String() string {
	text := r.registry + "/" + r.repository
	if r.insecure {
		text = "http://" + text
	}
	if r.tag != "" {
		text += ":" + r.tag
	}
	if r.digest != "" {
		text += "@" + r.digest
	}
	return text
}

// registryName is what a person knows the registry as.
func (r reference) registryName() string {
	if r.registry == dockerHub {
		return "Docker Hub"
	}
	return r.registry
}

// A blob an image is made of: its media type, digest and size.
type descriptor struct {
	MediaType string `json:"mediaType"`
	Digest    string `json:"digest"`
	Size      int64  `json:"size"`
	Platform  *struct {
		Architecture string `json:"architecture"`
		OS           string `json:"os"`
		Variant      string `json:"variant"`
	} `json:"platform"`
}

// A manifest, or an index of manifests for each platform, and its digest.
type manifest struct {
	MediaType string       `json:"mediaType"`
	Config    descriptor   `json:"config"`
	Layers    []descriptor `json:"layers"`
	Manifests []descriptor `json:"manifests"`
	digest    string
}

// An image's configuration, as much of it as commands need.
type imageConfiguration struct {
	Config struct {
		Env []string `json:"Env"`
	} `json:"config"`
}

const (
	mediaOCIIndex      = "application/vnd.oci.image.index.v1+json"
	mediaDockerList    = "application/vnd.docker.distribution.manifest.list.v2+json"
	mediaOCIManifest   = "application/vnd.oci.image.manifest.v1+json"
	mediaDockerV2      = "application/vnd.docker.distribution.manifest.v2+json"
	mediaDockerLayer   = "application/vnd.docker.image.rootfs.diff.tar.gzip"
	mediaOCILayer      = "application/vnd.oci.image.layer.v1.tar"
	mediaOCILayerGzip  = "application/vnd.oci.image.layer.v1.tar+gzip"
	mediaOCIForeign    = "application/vnd.oci.image.layer.nondistributable.v1.tar+gzip"
	mediaDockerForeign = "application/vnd.docker.image.rootfs.foreign.diff.tar.gzip"
)

// Why a registry refused, as a person is told it.
var (
	errNoImage = errors.New("no such image")
	errRefused = errors.New("refused")
)

// A registry's client for one repository, holding the token it was given. Cancelling its context ends what it is
// doing.
type registry struct {
	context   context.Context
	reference reference
	client    *http.Client
	token     string
}

func newRegistry(ctx context.Context, r reference) *registry {
	transport := http.DefaultTransport.(*http.Transport).Clone()
	transport.Proxy = nil
	transport.ResponseHeaderTimeout = registryTimeout
	// A connection left open between requests keeps an idle guest from being saved.
	transport.IdleConnTimeout = registryIdle
	return &registry{context: ctx, reference: r, client: &http.Client{Transport: transport}}
}

func (g *registry) url(path string) string {
	scheme, host := "https", g.reference.registry
	if g.reference.insecure {
		scheme = "http"
	}
	if host == dockerHub {
		host = dockerHubHost
	}
	return scheme + "://" + host + "/v2/" + g.reference.repository + path
}

// get asks for `path` in the repository, signing in for a token once if the registry asks for one, as Docker Hub
// does even for public images.
func (g *registry) get(path string, accept ...string) (*http.Response, error) {
	for attempt := 0; ; attempt++ {
		request, err := http.NewRequestWithContext(g.context, http.MethodGet, g.url(path), nil)
		if err != nil {
			return nil, err
		}
		request.Header.Set("User-Agent", "linux-agent")
		for _, each := range accept {
			request.Header.Add("Accept", each)
		}
		if g.token != "" {
			request.Header.Set("Authorization", "Bearer "+g.token)
		}
		response, err := g.client.Do(request)
		if err != nil {
			return nil, err
		}
		switch {
		case response.StatusCode == http.StatusOK:
			return response, nil
		case response.StatusCode == http.StatusUnauthorized && attempt == 0:
			challenge := response.Header.Get("WWW-Authenticate")
			response.Body.Close()
			if err := g.signIn(challenge); err != nil {
				return nil, err
			}
			continue
		case response.StatusCode == http.StatusNotFound:
			response.Body.Close()
			return nil, errNoImage
		case response.StatusCode == http.StatusUnauthorized || response.StatusCode == http.StatusForbidden:
			response.Body.Close()
			return nil, errRefused
		default:
			response.Body.Close()
			return nil, fmt.Errorf("%s answered %s", g.reference.registryName(), response.Status)
		}
	}
}

// signIn asks the service a Bearer challenge names for a token to pull the repository with, anonymously.
func (g *registry) signIn(challenge string) error {
	scheme, parameters, _ := strings.Cut(challenge, " ")
	if !strings.EqualFold(scheme, "Bearer") {
		return errRefused
	}
	fields := map[string]string{}
	for _, field := range splitChallenge(parameters) {
		if name, value, found := strings.Cut(field, "="); found {
			fields[strings.ToLower(strings.TrimSpace(name))] = strings.Trim(strings.TrimSpace(value), `"`)
		}
	}
	realm, err := url.Parse(fields["realm"])
	if err != nil || (realm.Scheme != "https" && !(g.reference.insecure && realm.Scheme == "http")) {
		return errRefused
	}
	query := realm.Query()
	if service := fields["service"]; service != "" {
		query.Set("service", service)
	}
	scope := fields["scope"]
	if scope == "" {
		scope = "repository:" + g.reference.repository + ":pull"
	}
	query.Set("scope", scope)
	realm.RawQuery = query.Encode()
	request, err := http.NewRequestWithContext(g.context, http.MethodGet, realm.String(), nil)
	if err != nil {
		return err
	}
	request.Header.Set("User-Agent", "linux-agent")
	response, err := g.client.Do(request)
	if err != nil {
		return err
	}
	defer response.Body.Close()
	if response.StatusCode != http.StatusOK {
		return errRefused
	}
	var answer struct {
		Token       string `json:"token"`
		AccessToken string `json:"access_token"`
	}
	if err := json.NewDecoder(io.LimitReader(response.Body, mostManifest)).Decode(&answer); err != nil {
		return err
	}
	g.token = answer.Token
	if g.token == "" {
		g.token = answer.AccessToken
	}
	if g.token == "" {
		return errRefused
	}
	return nil
}

// splitChallenge splits a challenge's parameters at the commas outside quotes.
func splitChallenge(text string) []string {
	var fields []string
	quoted, start := false, 0
	for index, character := range text {
		switch character {
		case '"':
			quoted = !quoted
		case ',':
			if !quoted {
				fields = append(fields, text[start:index])
				start = index + 1
			}
		}
	}
	return append(fields, text[start:])
}

// resolve finds the image's manifest for this guest's architecture.
func (g *registry) resolve() (manifest, error) {
	picked := g.reference.tag
	if g.reference.digest != "" {
		picked = g.reference.digest
	}
	found, err := g.manifest(picked)
	if err != nil {
		return manifest{}, err
	}
	if found.MediaType == mediaOCIIndex || found.MediaType == mediaDockerList {
		digest := ""
		for _, each := range found.Manifests {
			if each.Platform != nil && each.Platform.OS == "linux" && each.Platform.Architecture == runtime.GOARCH &&
				(each.Platform.Variant == "" || each.Platform.Variant == "v8" || runtime.GOARCH != "arm64") {
				digest = each.Digest
				break
			}
		}
		if digest == "" {
			return manifest{}, fmt.Errorf("there is no image for %s", runtime.GOARCH)
		}
		if found, err = g.manifest(digest); err != nil {
			return manifest{}, err
		}
	}
	if found.MediaType != mediaOCIManifest && found.MediaType != mediaDockerV2 {
		return manifest{}, fmt.Errorf("manifests of type %s are not supported", found.MediaType)
	}
	for _, layer := range found.Layers {
		if _, err := layerCompression(layer.MediaType); err != nil {
			return manifest{}, err
		}
	}
	return found, nil
}

func (g *registry) manifest(picked string) (manifest, error) {
	response, err := g.get("/manifests/"+picked, mediaOCIIndex, mediaDockerList, mediaOCIManifest, mediaDockerV2)
	if err != nil {
		return manifest{}, err
	}
	defer response.Body.Close()
	body, err := io.ReadAll(io.LimitReader(response.Body, mostManifest))
	if err != nil {
		return manifest{}, err
	}
	digest := digestOf(body)
	if digestPattern.MatchString(picked) && digest != picked {
		return manifest{}, fmt.Errorf("the manifest does not match its digest")
	}
	found := manifest{digest: digest}
	if err := json.Unmarshal(body, &found); err != nil {
		return manifest{}, fmt.Errorf("the manifest cannot be read: %v", err)
	}
	if found.MediaType == "" {
		found.MediaType, _, _ = strings.Cut(response.Header.Get("Content-Type"), ";")
	}
	return found, nil
}

// size is how many bytes pulling the image fetches.
func (m manifest) size() int64 {
	total := m.Config.Size
	for _, layer := range m.Layers {
		total += layer.Size
	}
	return total
}

// configuration fetches the image's configuration.
func (g *registry) configuration(m manifest) (imageConfiguration, error) {
	var configuration imageConfiguration
	body, err := g.blob(m.Config, nil)
	if err != nil {
		return configuration, err
	}
	defer body.Close()
	data, err := io.ReadAll(io.LimitReader(body, mostManifest))
	if err == nil {
		err = body.Close()
	}
	if err != nil {
		return configuration, err
	}
	if err := json.Unmarshal(data, &configuration); err != nil {
		return configuration, fmt.Errorf("the image's configuration cannot be read: %v", err)
	}
	return configuration, nil
}

// blob fetches a blob. What it reads is checked against the blob's digest and size as it is read: the reader fails
// at the end, and on Close, if they differ. `counted` is told how many bytes have arrived.
func (g *registry) blob(d descriptor, counted func(int64)) (io.ReadCloser, error) {
	if !digestPattern.MatchString(d.Digest) {
		return nil, fmt.Errorf("the digest %s is not supported", d.Digest)
	}
	response, err := g.get("/blobs/" + d.Digest)
	if err != nil {
		return nil, err
	}
	return &checkedReader{body: response.Body, hash: sha256.New(), want: d, counted: counted}, nil
}

type checkedReader struct {
	body    io.ReadCloser
	hash    hash.Hash
	want    descriptor
	read    int64
	counted func(int64)
	err     error
}

func (c *checkedReader) Read(buffer []byte) (int, error) {
	if c.err != nil {
		return 0, c.err
	}
	count, err := c.body.Read(buffer)
	c.hash.Write(buffer[:count])
	c.read += int64(count)
	if c.counted != nil && count > 0 {
		c.counted(int64(count))
	}
	if c.read > c.want.Size {
		c.err = fmt.Errorf("a download is longer than the manifest says")
		return count, c.err
	}
	if err == io.EOF {
		if c.read != c.want.Size || "sha256:"+hex.EncodeToString(c.hash.Sum(nil)) != c.want.Digest {
			c.err = fmt.Errorf("a download does not match its digest")
			return count, c.err
		}
	}
	return count, err
}

// Close drains what is left, so that the whole blob is checked, and closes the response.
func (c *checkedReader) Close() error {
	if c.err == nil {
		if _, err := io.Copy(io.Discard, c); err != nil && c.err == nil {
			c.err = err
		}
	}
	c.body.Close()
	return c.err
}

func digestOf(data []byte) string {
	sum := sha256.Sum256(data)
	return "sha256:" + hex.EncodeToString(sum[:])
}

// layerCompression says whether a layer is gzipped, or refuses one this cannot unpack.
func layerCompression(mediaType string) (bool, error) {
	switch mediaType {
	case mediaDockerLayer, mediaOCILayerGzip, mediaOCIForeign, mediaDockerForeign:
		return true, nil
	case mediaOCILayer:
		return false, nil
	}
	if strings.HasSuffix(mediaType, "+zstd") {
		return false, fmt.Errorf("layers compressed with zstd are not supported")
	}
	return false, fmt.Errorf("layers of type %s are not supported", mediaType)
}
