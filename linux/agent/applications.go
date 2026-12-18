package main

// Applications: the desktop entries of the environments' programs, which the host's launcher shows among its own. The
// agent finds them where the Desktop Entry specification has them, tells the worker what each is called, opens and
// looks like, again whenever they change, and starts one when the host asks for it by its ID: the environment's
// name, "/" and the entry's file's name. See services/vms/agent.md in DesktopOS.

import (
	"encoding/binary"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"maps"
	"os"
	"path"
	"path/filepath"
	"slices"
	"sort"
	"strings"
	"sync"
	"syscall"
	"time"
	"unicode/utf8"
)

const (
	entrySuffix = ".desktop"
	entryGroup  = "Desktop Entry"
	schemeType  = "x-scheme-handler/"

	// The most of an entry's file that is read.
	mostEntry = 256 << 10

	// What the host keeps of one, beyond which it takes none, and of its ID and how many there are.
	mostName         = 64
	mostKeywords     = 16
	mostKeyword      = 32
	mostTypes        = 64
	mostSchemes      = 16
	mostEntryID      = 128
	mostApplications = 64

	// How long after a change the entries are read again, so that installing a package reads them once.
	entriesRest = time.Second

	// How much of what a program it started writes to standard error is kept for the log.
	mostErrors = 4 << 10
)

// Where entries are in an environment, the first with a name taking the place of the rest, and in the user's home,
// before any environment's.
var entryDirectories = []string{"/usr/local/share/applications", "/usr/share/applications"}

const personalEntries = ".local/share/applications"

// An entry as its file has it.
type desktopEntry struct {
	name      string
	keywords  []string
	types     []string
	schemes   []string
	command   []string
	directory string
	icon      string
	// The names its windows may go by, the likeliest first.
	windows []string
	// Whether it is one of the user's own, in the home every environment has.
	personal bool
}

// An entry of an environment's that is shown.
type application struct {
	desktopEntry
	id       string
	pictures []picture
}

// parseEntry reads the keys of a desktop entry file's own group.
func parseEntry(text string) map[string]string {
	values := map[string]string{}
	inside := false
	for line := range strings.Lines(text) {
		line = strings.TrimRight(line, "\r\n")
		if strings.HasPrefix(line, "[") {
			inside = line == "["+entryGroup+"]"
			continue
		}
		if key, value, found := strings.Cut(line, "="); inside && found && !strings.HasPrefix(line, "#") {
			values[strings.TrimSpace(key)] = strings.TrimLeft(value, " ")
		}
	}
	return values
}

// unescape is a string value as it was before it was written in an entry.
func unescape(text string) string {
	return strings.NewReplacer(`\s`, " ", `\n`, "\n", `\t`, "\t", `\r`, "\r", `\\`, `\`, `\;`, ";").Replace(text)
}

// entryList is a value that lists several, each ended with a semicolon.
func entryList(text string) []string {
	var found []string
	item := strings.Builder{}
	for i := 0; i <= len(text); i++ {
		switch {
		case i == len(text) || text[i] == ';':
			if value := strings.TrimSpace(unescape(item.String())); value != "" {
				found = append(found, value)
			}
			item.Reset()
		case text[i] == '\\' && i+1 < len(text):
			item.WriteString(text[i : i+2])
			i++
		default:
			item.WriteByte(text[i])
		}
	}
	return found
}

// splitCommand splits an Exec value into its arguments, with its quotes undone and its field codes as they are.
func splitCommand(text string) ([]string, error) {
	var arguments []string
	argument := strings.Builder{}
	inside, quoted := false, false
	for i := 0; i < len(text); i++ {
		character := text[i]
		switch {
		case quoted && character == '\\' && i+1 < len(text):
			i++
			argument.WriteByte(text[i])
		case character == '"':
			quoted = !quoted
			inside = true
		case !quoted && (character == ' ' || character == '\t' || character == '\n'):
			if inside {
				arguments = append(arguments, argument.String())
				argument.Reset()
				inside = false
			}
		default:
			argument.WriteByte(character)
			inside = true
		}
	}
	if quoted {
		return nil, errors.New("its command has a quote with no end")
	}
	if inside {
		arguments = append(arguments, argument.String())
	}
	return arguments, nil
}

// expand puts what an entry is opened with, which may be nothing, in the places its command has for it.
func (e *desktopEntry) expand(opened []string) []string {
	var arguments []string
	for _, argument := range e.command {
		switch argument {
		case "%F", "%U":
			arguments = append(arguments, opened...)
			continue
		case "%f", "%u":
			if len(opened) > 0 {
				arguments = append(arguments, opened[0])
			}
			continue
		case "%i":
			if e.icon != "" {
				arguments = append(arguments, "--icon", e.icon)
			}
			continue
		}
		expanded := strings.Builder{}
		for i := 0; i < len(argument); i++ {
			if argument[i] != '%' || i+1 == len(argument) {
				expanded.WriteByte(argument[i])
				continue
			}
			i++
			switch argument[i] {
			case '%':
				expanded.WriteByte('%')
			case 'c':
				expanded.WriteString(e.name)
			case 'f', 'u':
				if len(opened) > 0 {
					expanded.WriteString(opened[0])
				}
			}
		}
		arguments = append(arguments, expanded.String())
	}
	return arguments
}

// program is what a command runs, past env and the variables it is given.
func program(command []string) string {
	for _, argument := range command {
		if name := path.Base(argument); name != "env" && !strings.Contains(argument, "=") && name != "" {
			return name
		}
	}
	return ""
}

// withinLimits cuts a text at a whole character so that it is no longer than `most` bytes.
func withinLimits(text string, most int) string {
	if len(text) <= most {
		return text
	}
	for most > 0 && !utf8.RuneStart(text[most]) {
		most--
	}
	return text[:most]
}

// shownText says whether a text is one the host shows: in UTF-8, with no control characters.
func shownText(text string) bool {
	return utf8.ValidString(text) && !strings.ContainsFunc(text, func(r rune) bool { return r < 0x20 || r == 0x7f })
}

// readRegular reads a file no longer than `most`, and nothing else, which could hold its reader up.
func readRegular(name string, most int64) ([]byte, error) {
	file, err := os.OpenFile(name, os.O_RDONLY|syscall.O_NONBLOCK, 0)
	if err != nil {
		return nil, err
	}
	defer file.Close()
	information, err := file.Stat()
	if err != nil {
		return nil, err
	}
	if !information.Mode().IsRegular() || information.Size() > most {
		return nil, fmt.Errorf("%s is not a file that can be read", name)
	}
	return io.ReadAll(io.LimitReader(file, most))
}

// readEntry reads the entry in `file`, a path in `root`. It returns none for what is not an application to show: one
// hidden, for another desktop or for a terminal. `missing` says that its program is not there.
func readEntry(root, file string) (entry *desktopEntry, missing bool) {
	data, err := readRegular(file, mostEntry)
	if err != nil {
		return nil, true
	}
	values := parseEntry(string(data))
	if values["Type"] != "Application" || values["NoDisplay"] == "true" || values["Hidden"] == "true" ||
		values["Terminal"] == "true" {
		return nil, false
	}
	desktop := value(windowVariables, "XDG_CURRENT_DESKTOP")
	if only, found := values["OnlyShowIn"]; found && !slices.Contains(entryList(only), desktop) {
		return nil, false
	}
	if slices.Contains(entryList(values["NotShowIn"]), desktop) {
		return nil, false
	}
	command, err := splitCommand(unescape(values["Exec"]))
	if err != nil || len(command) == 0 {
		return nil, false
	}
	places := []string{"PATH=/usr/local/bin:/usr/bin:/bin:/usr/local/games:/usr/games"}
	for _, name := range []string{unescape(values["TryExec"]), command[0]} {
		if name == "" {
			continue
		}
		found, err := lookPath(root, name, places)
		if err == nil {
			found, err = insideRoot(root, found, true)
		}
		if err != nil || !isFile(found) {
			return nil, true
		}
	}

	entry = &desktopEntry{
		name:      withinLimits(unescape(values["Name"]), mostName),
		command:   command,
		directory: unescape(values["Path"]),
		icon:      unescape(values["Icon"]),
	}
	if entry.name == "" || !shownText(entry.name) {
		return nil, false
	}
	for _, keyword := range append(entryList(values["GenericName"]), entryList(values["Keywords"])...) {
		if len(entry.keywords) < mostKeywords && len(keyword) <= mostKeyword && shownText(keyword) {
			entry.keywords = append(entry.keywords, keyword)
		}
	}
	for _, kind := range entryList(values["MimeType"]) {
		if scheme, found := strings.CutPrefix(kind, schemeType); found {
			if len(entry.schemes) < mostSchemes {
				entry.schemes = append(entry.schemes, scheme)
			}
		} else if len(entry.types) < mostTypes {
			entry.types = append(entry.types, kind)
		}
	}
	for _, name := range []string{strings.TrimSuffix(filepath.Base(file), entrySuffix),
		unescape(values["StartupWMClass"]), program(command)} {
		if name != "" && !slices.Contains(entry.windows, name) {
			entry.windows = append(entry.windows, name)
		}
	}
	return entry, false
}

// shortName is the least of a reference that names it, as a person writes it.
func (r reference) shortName() string {
	name := strings.TrimPrefix(r.String(), dockerHub+"/")
	return strings.TrimPrefix(name, "library/")
}

// installedEnvironments returns the environments on the disk, the default first.
func installedEnvironments() []*environment {
	var found []*environment
	filepath.WalkDir(environmentsRoot, func(name string, entry os.DirEntry, err error) error {
		if err != nil || !entry.IsDir() {
			return nil
		}
		if _, err := os.Lstat(filepath.Join(name, installedFile)); err != nil {
			if entry.Name() == "root" {
				// One that is being installed.
				return filepath.SkipDir
			}
			return nil
		}
		var image installedImage
		if data, err := readRegular(filepath.Join(name, installedFile), mostEntry); err == nil &&
			json.Unmarshal(data, &image) == nil {
			if environment, _, err := findEnvironment(image.Reference); err == nil {
				found = append(found, environment)
			}
		}
		return filepath.SkipDir
	})
	first, _, _ := findEnvironment("")
	sort.SliceStable(found, func(a, b int) bool { return found[a] == first && found[b] != first })
	return found
}

// entry returns an entry by its file's name, without its suffix, or none if it has none to show. One of the user's own
// comes first, where its program is in the environment.
func (e *environment) entry(name string, user account) *desktopEntry {
	if name == "" || name != filepath.Base(name) {
		return nil
	}
	if entry, missing := readEntry(e.root(), filepath.Join(user.home, personalEntries, name+entrySuffix)); !missing {
		if entry != nil {
			entry.personal = true
		}
		return entry
	}
	for _, directory := range entryDirectories {
		file, err := insideRoot(e.root(), path.Join(directory, name+entrySuffix), true)
		if err == nil && isFile(file) {
			entry, _ := readEntry(e.root(), file)
			return entry
		}
	}
	return nil
}

func isFile(name string) bool {
	information, err := os.Stat(name)
	return err == nil && information.Mode().IsRegular()
}

// entryPlaces are the directories an environment's entries are in, the user's own first.
func (e *environment) entryPlaces(user account) []string {
	places := []string{filepath.Join(user.home, personalEntries)}
	for _, directory := range entryDirectories {
		if inside, err := insideRoot(e.root(), directory, true); err == nil {
			places = append(places, inside)
		}
	}
	return places
}

// findApplications reads the entries of environments. One of the user's own is the first environment's that has its
// program.
func findApplications(environments []*environment, user account) []application {
	var found []application
	taken := map[string]bool{}
	for _, environment := range environments {
		names := map[string]bool{}
		for _, place := range environment.entryPlaces(user) {
			files, _ := os.ReadDir(place)
			for _, file := range files {
				if name, entry := strings.CutSuffix(file.Name(), entrySuffix); entry {
					names[name] = true
				}
			}
		}
		for _, name := range slices.Sorted(maps.Keys(names)) {
			id := environment.reference.shortName() + "/" + name
			entry := environment.entry(name, user)
			if entry == nil || len(id) > mostEntryID || !shownText(id) || (entry.personal && taken[name]) {
				continue
			}
			taken[name] = taken[name] || entry.personal
			found = append(found, application{desktopEntry: *entry, id: id,
				pictures: entryPictures(environment.root(), user, entry.icon)})
		}
	}
	if len(found) > mostApplications {
		logf("%d of Linux's %d applications are shown", mostApplications, len(found))
		found = found[:mostApplications]
	}
	return found
}

// message is an application as the worker is told of it.
func (a *application) message() []byte {
	text := func(payload []byte, value string) []byte {
		return append(binary.LittleEndian.AppendUint32(payload, uint32(len(value))), value...)
	}
	texts := func(payload []byte, values []string) []byte {
		payload = binary.LittleEndian.AppendUint32(payload, uint32(len(values)))
		for _, value := range values {
			payload = text(payload, value)
		}
		return payload
	}
	payload := text(text(nil, a.id), a.name)
	for _, values := range [][]string{a.keywords, a.windows, a.types, a.schemes} {
		payload = texts(payload, values)
	}
	payload = binary.LittleEndian.AppendUint32(payload, uint32(len(a.pictures)))
	for _, each := range a.pictures {
		payload = append(binary.LittleEndian.AppendUint32(payload, uint32(each.side)), each.pixels...)
	}
	return payload
}

// What the worker has been told of the applications, or is to be told once it asks who the agent is.
var applications = struct {
	// Filled whenever they are to be told again: when the worker has not heard of them, and when they may have changed.
	untold, changed chan struct{}
	// Closed once they have been read since Linux started, until when one waits to be opened, so that the host knows
	// whose its windows are.
	read     chan struct{}
	readOnce sync.Once
}{untold: make(chan struct{}, 1), changed: make(chan struct{}, 1), read: make(chan struct{})}

func poke(channel chan struct{}) {
	select {
	case channel <- struct{}{}:
	default:
	}
}

// watchApplications tells the worker of Linux's applications with `send` each time it connects and each time they
// change.
func watchApplications(send func(kind uint32, payload []byte) error) {
	user := waitForUser()
	watch := watchDirectories(applications.changed)
	var messages [][]byte
	for {
		environments := installedEnvironments()
		for _, environment := range environments {
			watch(environment.entryPlaces(user))
		}
		var now [][]byte
		for _, each := range findApplications(environments, user) {
			now = append(now, each.message())
		}
		if !slices.EqualFunc(now, messages, slices.Equal) {
			messages = now
			tellApplications(send, messages)
		}
		applications.readOnce.Do(func() { close(applications.read) })
		for waiting := true; waiting; {
			select {
			case <-applications.untold:
				tellApplications(send, messages)
			case <-applications.changed:
				time.Sleep(entriesRest)
				select {
				case <-applications.changed:
				default:
				}
				waiting = false
			}
		}
	}
}

// tellApplications sends the worker each, and then that those are all of them. It is told again when it connects again,
// so nothing is lost with a connection that ends.
func tellApplications(send func(kind uint32, payload []byte) error, messages [][]byte) {
	for _, message := range messages {
		if send(messageApplication, message) != nil {
			return
		}
	}
	send(messageApplications, nil)
}

// watchDirectories returns a function that watches directories, or the nearest there is above each, besides those
// watched before. A change in any fills `changed`.
func watchDirectories(changed chan struct{}) func(directories []string) {
	fd, err := syscall.InotifyInit1(syscall.IN_CLOEXEC)
	if err != nil {
		logf("watching Linux's applications: %v", err)
		return func([]string) {}
	}
	go func() {
		buffer := make([]byte, 64<<10)
		for {
			count, err := syscall.Read(fd, buffer)
			if err == syscall.EINTR {
				continue
			}
			if err != nil || count <= 0 {
				return
			}
			poke(changed)
		}
	}()
	return func(directories []string) {
		for _, directory := range directories {
			events := uint32(syscall.IN_CREATE | syscall.IN_DELETE | syscall.IN_MOVED_FROM | syscall.IN_MOVED_TO |
				syscall.IN_CLOSE_WRITE)
			for {
				_, err := syscall.InotifyAddWatch(fd, directory, events|syscall.IN_ONLYDIR)
				if err == nil || directory == "/" {
					break
				}
				directory = filepath.Dir(directory)
				events = syscall.IN_CREATE | syscall.IN_MOVED_TO
			}
		}
	}
}

// openApplication starts an application by its ID, with the files and URLs it opens, and answers once it runs. It
// outlives the session, and counts as a command while it runs.
func (s *session) openApplication(user account, id string, opened []string) {
	<-applications.read
	slash := strings.LastIndex(id, "/")
	if slash < 0 {
		s.fail("%s: no such application", id)
		return
	}
	inside, _, err := findEnvironment(id[:slash])
	if err != nil {
		s.fail("%s: no such application", id)
		return
	}
	if !s.obtain(inside, id[:slash], id[:slash], false, user) {
		return
	}
	entry := inside.entry(id[slash+1:], user)
	if entry == nil {
		s.fail("%s: no such application", id)
		return
	}

	root, _, environment := surroundings(inside, user, nil)
	arguments := entry.expand(opened)
	program, err := lookPath(root, arguments[0], environment)
	if err != nil {
		s.fail("%v", err)
		return
	}
	reading, writing, err := os.Pipe()
	if err != nil {
		s.fail("making a pipe: %v", err)
		return
	}
	_, ended, err := children.start(func() (int, error) {
		return syscall.ForkExec(program, arguments, &syscall.ProcAttr{
			Dir:   startIn(root, entry.directory, user),
			Env:   environment,
			Files: []uintptr{devNull().Fd(), devNull().Fd(), writing.Fd()},
			Sys: &syscall.SysProcAttr{
				Setsid:     true,
				Chroot:     root,
				Credential: &syscall.Credential{Uid: userID, Gid: userID, Groups: []uint32{userID}},
			},
		})
	})
	writing.Close()
	if err != nil {
		reading.Close()
		s.fail("%s: %v", arguments[0], err)
		return
	}
	commandStarted()
	go followApplication(id, reading, ended)
	s.exit(0)
}

// followApplication waits for an application to end, and logs the last of what it wrote if it failed.
func followApplication(id string, errors *os.File, ended chan syscall.WaitStatus) {
	var last struct {
		sync.Mutex
		text []byte
	}
	go func() {
		defer errors.Close()
		buffer := make([]byte, 16<<10)
		for {
			count, err := errors.Read(buffer)
			if count > 0 {
				last.Lock()
				last.text = append(last.text, buffer[:count]...)
				last.text = last.text[max(0, len(last.text)-mostErrors):]
				last.Unlock()
			}
			if err != nil {
				return
			}
		}
	}()
	status := <-ended
	commandEnded()
	if status.Exited() && status.ExitStatus() == 0 {
		return
	}
	time.Sleep(drainTime)
	last.Lock()
	defer last.Unlock()
	how := fmt.Sprintf("status %d", status.ExitStatus())
	if status.Signaled() {
		how = status.Signal().String()
	}
	logf("%s ended with %s: %s", id, how, strings.TrimSpace(string(last.text)))
}
