package main

// Icons: an application's, as the pictures the host's launcher draws, from the places the Icon Theme specification has
// every program put its own. Scalable ones are drawn by resvg, in the session's root as the user, since they are a
// package's to write.

import (
	"bytes"
	"errors"
	"fmt"
	"image"
	"image/draw"
	_ "image/png"
	"io"
	"os"
	"path"
	"path/filepath"
	"strconv"
	"strings"
	"syscall"
	"time"
)

const (
	iconDrawer = "/usr/bin/resvg"
	// The most an icon's file holds and is wide, and how long drawing one may take.
	mostIcon     = 4 << 20
	mostIconSide = 1024
	iconTimeout  = 5 * time.Second
)

// The sizes an icon is told in, in pixels, the last the most the host keeps.
var pictureSides = []int{16, 32, 48, 64}

// The sizes icons come in, in the directories named for them.
var iconSides = []int{16, 22, 24, 32, 36, 40, 48, 64, 72, 96, 128, 192, 256, 512, 1024}

// A square picture: each pixel blue, green, red and alpha, the colors multiplied by the alpha.
type picture struct {
	side   int
	pixels []byte
}

// The pictures of the icons read before, by their files, each while its files are as they were.
var iconsRead = map[string]struct {
	pictures []picture
	stamp    string
}{}

// entryPictures returns the pictures of an icon, a file's path or a name, none if there is none.
func entryPictures(root string, user account, icon string) []picture {
	scalable, files := iconFiles(root, user, icon)
	if scalable == "" && len(files) == 0 {
		return nil
	}
	key, stamp := scalable, stampOf(scalable)
	for _, file := range files {
		key, stamp = key+"\n"+file, stamp+stampOf(file)
	}
	if read, found := iconsRead[key]; found && read.stamp == stamp {
		return read.pictures
	}
	pictures := drawPictures(scalable, files)
	read := iconsRead[key]
	read.pictures, read.stamp = pictures, stamp
	iconsRead[key] = read
	return pictures
}

func stampOf(file string) string {
	information, err := os.Stat(file)
	if err != nil {
		return ";"
	}
	return fmt.Sprintf("%d:%d;", information.Size(), information.ModTime().UnixNano())
}

// iconFiles finds an icon's files: the scalable one, if there is one, and the pictures, the smallest first.
func iconFiles(root string, user account, icon string) (scalable string, files []string) {
	add := func(file string, err error) {
		if err != nil || !isFile(file) {
			return
		}
		switch strings.ToLower(filepath.Ext(file)) {
		case ".svg", ".svgz":
			if scalable == "" {
				scalable = file
			}
		case ".png":
			files = append(files, file)
		}
	}
	if path.IsAbs(icon) {
		if strings.HasPrefix(icon, user.home+"/") {
			add(icon, nil)
		} else {
			add(insideRoot(root, icon, true))
		}
		return
	}
	if icon == "" || strings.Contains(icon, "/") {
		return
	}
	for _, suffix := range []string{".png", ".svg", ".xpm"} {
		icon = strings.TrimSuffix(icon, suffix)
	}
	inTheme := func(directory func(name string) (string, error)) {
		add(directory("scalable/apps/" + icon + ".svg"))
		for _, side := range iconSides {
			add(directory(fmt.Sprintf("%dx%d/apps/%s.png", side, side, icon)))
		}
	}
	inTheme(func(name string) (string, error) {
		return filepath.Join(user.home, ".local/share/icons/hicolor", name), nil
	})
	for _, data := range []string{"/usr/local/share", "/usr/share"} {
		if scalable == "" && len(files) == 0 {
			inTheme(func(name string) (string, error) {
				return insideRoot(root, path.Join(data, "icons/hicolor", name), true)
			})
		}
	}
	if scalable == "" && len(files) == 0 {
		add(insideRoot(root, "/usr/share/pixmaps/"+icon+".png", true))
		add(insideRoot(root, "/usr/share/pixmaps/"+icon+".svg", true))
	}
	return
}

// drawPictures makes an icon's pictures of each size, each from the picture of that size, the scalable one or the next
// larger one, and one of its own size where every one is smaller than them all.
func drawPictures(scalable string, files []string) []picture {
	var images []*image.RGBA
	for _, file := range files {
		if data, err := readRegular(file, mostIcon); err == nil {
			if square, err := decodeSquare(data); err == nil {
				images = append(images, square)
			}
		}
	}
	var drawing []byte
	if scalable != "" {
		drawing, _ = readRegular(scalable, mostIcon)
	}
	var pictures []picture
	for _, side := range pictureSides {
		var from *image.RGBA
		for _, each := range images {
			if each.Rect.Dx() >= side && (from == nil || each.Rect.Dx() < from.Rect.Dx()) {
				from = each
			}
		}
		if drawing != nil && (from == nil || from.Rect.Dx() != side) {
			drawn, err := drawScalable(drawing, side)
			if err == nil {
				from = drawn
			} else {
				logf("drawing %s: %v", scalable, err)
				drawing = nil
			}
		}
		if from != nil {
			pictures = append(pictures, shrink(from, side))
		}
	}
	if len(pictures) == 0 {
		var largest *image.RGBA
		for _, each := range images {
			if largest == nil || each.Rect.Dx() > largest.Rect.Dx() {
				largest = each
			}
		}
		if largest != nil {
			pictures = append(pictures, shrink(largest, largest.Rect.Dx()))
		}
	}
	return pictures
}

// decodeSquare reads a picture, centered in a square.
func decodeSquare(data []byte) (*image.RGBA, error) {
	header, _, err := image.DecodeConfig(bytes.NewReader(data))
	if err != nil {
		return nil, err
	}
	side := max(header.Width, header.Height)
	if side == 0 || side > mostIconSide {
		return nil, errors.New("a picture of a size no icon has")
	}
	decoded, _, err := image.Decode(bytes.NewReader(data))
	if err != nil {
		return nil, err
	}
	bounds := decoded.Bounds()
	square := image.NewRGBA(image.Rect(0, 0, side, side))
	corner := image.Pt((side-bounds.Dx())/2, (side-bounds.Dy())/2)
	draw.Draw(square, image.Rectangle{Min: corner, Max: corner.Add(bounds.Size())}, decoded, bounds.Min, draw.Src)
	return square, nil
}

// shrink averages a square picture down to a side no longer than its own.
func shrink(from *image.RGBA, side int) picture {
	whole := from.Rect.Dx()
	made := picture{side, make([]byte, 0, side*side*4)}
	// How much of a pixel along one axis, from `at` on, falls in the picture's `index`th, in units of 1/side.
	overlap := func(at, index int) int {
		return min((at+1)*side, (index+1)*whole) - max(at*side, index*whole)
	}
	for y := range side {
		for x := range side {
			var sums [4]int
			for fromY := y * whole / side; fromY*side < (y+1)*whole; fromY++ {
				for fromX := x * whole / side; fromX*side < (x+1)*whole; fromX++ {
					weight := overlap(fromX, x) * overlap(fromY, y)
					for channel, value := range from.Pix[from.PixOffset(fromX, fromY):][:4] {
						sums[channel] += int(value) * weight
					}
				}
			}
			total := whole * whole
			pixel := [4]byte{}
			for channel := range sums {
				pixel[channel] = byte((sums[channel] + total/2) / total)
			}
			made.pixels = append(made.pixels, pixel[2], pixel[1], pixel[0], pixel[3])
		}
	}
	return made
}

// drawScalable draws an SVG, `side` pixels square.
func drawScalable(drawing []byte, side int) (*image.RGBA, error) {
	input, inputEnd, err := os.Pipe()
	if err != nil {
		return nil, err
	}
	defer inputEnd.Close()
	outputEnd, output, err := os.Pipe()
	if err != nil {
		input.Close()
		return nil, err
	}
	defer outputEnd.Close()
	size := strconv.Itoa(side)
	pid, ended, err := children.start(func() (int, error) {
		return syscall.ForkExec(iconDrawer, []string{iconDrawer, "--quiet", "--skip-system-fonts", "--width", size,
			"--height", size, "-", "-c"}, &syscall.ProcAttr{
			Dir:   "/",
			Env:   []string{"PATH=/usr/bin"},
			Files: []uintptr{input.Fd(), output.Fd(), devNull().Fd()},
			Sys: &syscall.SysProcAttr{
				Setsid:     true,
				Chroot:     sessionRoot,
				Credential: &syscall.Credential{Uid: userID, Gid: userID, Groups: []uint32{userID}},
			},
		})
	})
	input.Close()
	output.Close()
	if err != nil {
		return nil, err
	}
	timer := time.AfterFunc(iconTimeout, func() { children.signal(pid, syscall.SIGKILL) })
	defer timer.Stop()
	go func() {
		inputEnd.Write(drawing)
		inputEnd.Close()
	}()
	drawn, err := io.ReadAll(io.LimitReader(outputEnd, mostIcon))
	outputEnd.Close()
	status := <-ended
	if err != nil {
		return nil, err
	}
	if !status.Exited() || status.ExitStatus() != 0 {
		return nil, fmt.Errorf("it ended with %#x", uint32(status))
	}
	square, err := decodeSquare(drawn)
	if err != nil {
		return nil, err
	}
	if square.Rect.Dx() < side {
		return nil, errors.New("it drew a smaller picture")
	}
	return square, nil
}
