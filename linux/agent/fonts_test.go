package main

import (
	"encoding/xml"
	"strings"
	"testing"
)

func TestFontconfigLanguage(t *testing.T) {
	for tag, want := range map[string]string{
		"ja": "ja", "ko": "ko", "zh-Hans": "zh-cn", "zh-Hant": "zh-tw", "zh-Hant-HK": "zh-hk", "pt-BR": "pt-br",
		"sr-Latn": "sr", "es-419": "es-419", "zh": "zh",
	} {
		if got := fontconfigLanguage(tag); got != want {
			t.Errorf("fontconfigLanguage(%q) = %q, want %q", tag, got, want)
		}
	}
}

func TestFontsFile(t *testing.T) {
	read := families{aliases: map[string][]string{}, languages: map[string][]string{}}
	// The person's folder comes first, and keeps what it names.
	read.read([]byte("alias Arial = Mine\nfallback My Fallback\n"))
	read.read([]byte(`# A comment
alias Arial = Arimo
alias sans-serif = Arimo, Noto Sans
alias Q&A = A <B>
alias empty =
fallback Noto Sans
fallback Noto Sans CJK JP
fallback Noto Sans CJK KR
fallback Noto Color Emoji
language Noto Sans CJK JP = ja
language Noto Sans CJK KR = ko, ja
nonsense
`))
	file := string(read.fontsFile())

	var parsed struct{}
	if err := xml.Unmarshal([]byte(file), &parsed); err != nil {
		t.Fatalf("not XML: %v\n%s", err, file)
	}
	for _, want := range []string{
		"<dir>/User/Fonts</dir>",
		`<alias binding="same"><family>Arial</family><accept><family>Mine</family></accept></alias>`,
		`<family>Q&amp;A</family><accept><family>A &lt;B&gt;</family></accept>`,
		// A generic family is its families and then the fallback, the language's first among those drawn for
		// languages.
		`<test name="lang" compare="contains"><string>ko</string></test><test name="family"><string>sans-serif</string>` +
			`</test><edit name="family" mode="prepend" binding="same"><string>Arimo</string><string>Noto Sans</string>` +
			`<string>My Fallback</string><string>Noto Sans CJK KR</string><string>Noto Sans CJK JP</string>` +
			`<string>Noto Color Emoji</string></edit>`,
		`<match target="pattern"><test name="family"><string>sans-serif</string></test><edit name="family" ` +
			`mode="prepend" binding="same"><string>Arimo</string><string>Noto Sans</string><string>My Fallback</string>` +
			`<string>Noto Sans CJK JP</string><string>Noto Sans CJK KR</string>`,
		// And any other family the fallback after everything else.
		`<string>ja</string></test><edit name="family" mode="append_last" binding="same"><string>My Fallback</string>` +
			`<string>Noto Sans</string><string>Noto Sans CJK JP</string><string>Noto Sans CJK KR</string>`,
		`<match target="pattern"><edit name="family" mode="append_last" binding="same"><string>My Fallback</string>`,
	} {
		if !strings.Contains(file, want) {
			t.Errorf("missing %s\nin\n%s", want, file)
		}
	}
	for _, unwanted := range []string{"<family>Arimo</family></accept>", "empty", "nonsense"} {
		if strings.Contains(file, unwanted) {
			t.Errorf("has %s\nin\n%s", unwanted, file)
		}
	}
	// Japanese is tested for the family first named for it: once for sans-serif and once for the rest.
	if count := strings.Count(file, "<string>ja</string>"); count != 2 {
		t.Errorf("ja tested %d times", count)
	}
}
