package main

// The desktop's fonts in environments. The host shares its font folders with Linux to read, at the same paths, and
// each environment is given a fontconfig file that has its programs find those fonts and take the families the
// desktop takes for a name, from the folders' Families.txt files, which DesktopOS's fonts/Families.txt describes.
// See services/vms.md#fonts.

import (
	"bufio"
	"bytes"
	"encoding/xml"
	"errors"
	"os"
	"path/filepath"
	"strings"
)

// The host's font folders, the person's first, as the host's font manager reads them.
var fontFolders = []string{"/User/Fonts", "/Desktop/Fonts"}

// Where an environment's fontconfig reads the file: after a person's own configuration (50-user.conf) and the
// administrator's (51-local.conf), so that theirs comes first, and before the distribution's choices of families
// (60-latin.conf and those after it), so that the desktop's come before those.
const fontsConfiguration = "/etc/fonts/conf.d/52-desktop.conf"

// The families fontconfig takes as standing for others, whose fonts a person installs under other names.
var genericFamilies = map[string]bool{
	"sans-serif": true, "serif": true, "monospace": true, "cursive": true, "fantasy": true, "system-ui": true,
	"emoji": true, "math": true,
}

// What the font folders' Families.txt files say, merged as the host's font manager merges them.
type families struct {
	// Names, each with the families taken for it, in the order first named. The first folder to name one keeps it.
	names   []string
	aliases map[string][]string
	// The families fallback tries first, in order.
	fallback []string
	// Families, each with the BCP 47 tags of the languages its glyphs are drawn for, in the order first named. The
	// first folder to name one keeps it.
	drawn     []string
	languages map[string][]string
}

func foldName(name string) string {
	return strings.ToLower(name)
}

// read adds what a Families.txt file holds, if `data` is one.
func (f *families) read(data []byte) {
	lines := bufio.NewScanner(bytes.NewReader(data))
	for lines.Scan() {
		text := strings.Trim(lines.Text(), " \t\r")
		keyword, rest, found := strings.Cut(text, " ")
		if text == "" || strings.HasPrefix(text, "#") || !found {
			continue
		}
		if keyword == "fallback" {
			if family := strings.Trim(rest, " \t\r"); family != "" {
				f.fallback = append(f.fallback, family)
			}
			continue
		}
		name, list, found := strings.Cut(rest, "=")
		name = strings.Trim(name, " \t\r")
		if !found || name == "" {
			continue
		}
		var values []string
		for _, value := range strings.Split(list, ",") {
			if value = strings.Trim(value, " \t\r"); value != "" {
				values = append(values, value)
			}
		}
		key := foldName(name)
		switch keyword {
		case "alias":
			if _, named := f.aliases[key]; !named {
				f.aliases[key] = values
				f.names = append(f.names, name)
			}
		case "language":
			if _, named := f.languages[key]; !named {
				f.languages[key] = values
				f.drawn = append(f.drawn, name)
			}
		}
	}
}

// fontconfigLanguage is what fontconfig calls the language a BCP 47 tag names: the language and its region in
// lower case, and Chinese with no region by the region its script is written in.
func fontconfigLanguage(tag string) string {
	parts := strings.Split(strings.ToLower(tag), "-")
	language, script, region := parts[0], "", ""
	for _, part := range parts[1:] {
		switch {
		case len(part) == 4:
			script = part
		case len(part) == 2 || (len(part) == 3 && part[0] >= '0' && part[0] <= '9'):
			region = part
		}
	}
	if language == "zh" && region == "" {
		region = map[string]string{"hans": "cn", "hant": "tw"}[script]
	}
	if region == "" {
		return language
	}
	return language + "-" + region
}

// fontsFile is the fontconfig file for the font folders and what `f` says of them.
func (f *families) fontsFile() []byte {
	var out bytes.Buffer
	text := func(value string) string {
		var escaped bytes.Buffer
		xml.EscapeText(&escaped, []byte(value))
		return escaped.String()
	}
	familyList := func(element string, list []string) {
		for _, family := range list {
			out.WriteString("<" + element + ">" + text(family) + "</" + element + ">")
		}
	}
	out.WriteString("<?xml version=\"1.0\"?>\n<!DOCTYPE fontconfig SYSTEM \"urn:fontconfig:fonts.dtd\">\n")
	out.WriteString("<!-- The desktop's fonts and the families it takes for names. Linux writes this file as it starts, " +
		"so a change to it is lost; a person's own fontconfig file comes first. -->\n<fontconfig>\n")
	for _, folder := range fontFolders {
		out.WriteString("  <dir>" + text(folder) + "</dir>\n")
	}

	// Fallback tries the families of the fallback lines after those asked for. Among those drawn for languages, it
	// tries first the one drawn for the program's language, as the host does for the characters of that language's
	// script.
	drawn := map[string]bool{}
	for _, family := range f.drawn {
		drawn[foldName(family)] = true
	}
	fallbackFirst := func(first string) []string {
		var ordered []string
		placed := false
		for _, family := range f.fallback {
			if drawn[foldName(family)] {
				if !placed {
					ordered, placed = append(ordered, first), true
				}
				if foldName(family) == foldName(first) {
					continue
				}
			}
			ordered = append(ordered, family)
		}
		if !placed {
			ordered = append(ordered, first)
		}
		return ordered
	}
	type languageFallback struct {
		language string
		families []string
	}
	var languages []languageFallback
	tested := map[string]bool{}
	for _, family := range f.drawn {
		for _, tag := range f.languages[foldName(family)] {
			if language := fontconfigLanguage(tag); language != "" && !tested[language] {
				tested[language] = true
				languages = append(languages, languageFallback{language, fallbackFirst(family)})
			}
		}
	}
	unique := func(lists ...[]string) []string {
		var joined []string
		seen := map[string]bool{}
		for _, list := range lists {
			for _, family := range list {
				if !seen[foldName(family)] {
					seen[foldName(family)] = true
					joined = append(joined, family)
				}
			}
		}
		return joined
	}
	edit := func(mode string, families []string) {
		out.WriteString("<edit name=\"family\" mode=\"" + mode + "\" binding=\"same\">")
		familyList("string", families)
		out.WriteString("</edit></match>\n")
	}
	languageTest := func(language string) {
		out.WriteString("<test name=\"lang\" compare=\"contains\"><string>" + text(language) + "</string></test>")
	}

	// A name a font is installed under is that font. A generic family, which none is, is its families and then the
	// fallback families, ahead of the distribution's choices for it, which its fonts are often among.
	for _, name := range f.names {
		families := f.aliases[foldName(name)]
		if len(families) == 0 {
			continue
		}
		if !genericFamilies[foldName(name)] {
			out.WriteString("  <alias binding=\"same\"><family>" + text(name) + "</family><accept>")
			familyList("family", families)
			out.WriteString("</accept></alias>\n")
			continue
		}
		named := "<test name=\"family\"><string>" + text(name) + "</string></test>"
		for _, language := range languages {
			out.WriteString("  <match target=\"pattern\">")
			languageTest(language.language)
			out.WriteString(named)
			edit("prepend", unique(families, language.families))
		}
		out.WriteString("  <match target=\"pattern\">" + named)
		edit("prepend", unique(families, f.fallback))
	}

	// And after everything else, for any other family.
	for _, language := range languages {
		out.WriteString("  <match target=\"pattern\">")
		languageTest(language.language)
		edit("append_last", language.families)
	}
	if len(f.fallback) > 0 {
		out.WriteString("  <match target=\"pattern\">")
		edit("append_last", f.fallback)
	}
	out.WriteString("</fontconfig>\n")
	return out.Bytes()
}

// desktopFonts is the fontconfig file for the host's font folders shared with Linux, or nil where none is.
func desktopFonts() []byte {
	read := families{aliases: map[string][]string{}, languages: map[string][]string{}}
	shared := false
	for _, folder := range fontFolders {
		if information, err := os.Stat(filepath.Join(hostMount, folder)); err != nil || !information.IsDir() {
			continue
		}
		shared = true
		if data, err := os.ReadFile(filepath.Join(hostMount, folder, "Families.txt")); err == nil {
			read.read(data)
		}
	}
	if !shared {
		return nil
	}
	return read.fontsFile()
}

// giveFonts writes the environment's fontconfig file, or removes it where the host shares no fonts.
func (e *environment) giveFonts() {
	name, err := insideRoot(e.root(), fontsConfiguration, false)
	if err == nil {
		data := desktopFonts()
		switch existing, readErr := os.ReadFile(name); {
		case data == nil:
			if err = os.Remove(name); errors.Is(err, os.ErrNotExist) {
				err = nil
			}
		case readErr == nil && bytes.Equal(existing, data):
		default:
			if err = os.MkdirAll(filepath.Dir(name), 0o755); err == nil {
				err = replaceFile(name, data, 0o644)
			}
		}
	}
	if err != nil {
		logf("giving %s the desktop's fonts: %v", e.reference, err)
	}
}
