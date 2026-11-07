# Decodes each clip through VA-API on the GPU and in software, and compares the frames.
# H.264, HEVC and VP9 define their decoding exactly, so every frame's MD5 must match. MPEG-2 bounds
# its inverse DCT's error rather than defining it (IEEE 1180), so two correct decoders differ in the
# last bits: each frame must be within MINIMUM_PSNR dB of the software decode's instead.
# Run from its own directory, with the clips beside it: zsh vaapi-check.sh
# FFmpeg is /User/Apps/ffmpeg/ffmpeg, or $FFMPEG. See README.md.
ff=${FFMPEG:-/User/Apps/ffmpeg/ffmpeg}
cd ${0:h}
failures=0

# Two of FFmpeg's own inverse DCTs differ by 63 to 66 dB on the MPEG-2 clip here; a wrong
# reference or misplaced chroma falls far below this.
MINIMUM_PSNR=45

# MPEG-2, which no clip here has: encoded from the H.264 clip in software first.
if [[ ! -e bear-mpeg2.ts ]]; then
  $ff -hide_banner -loglevel error -i bear-1280x720.mp4 -an -c:v mpeg2video -q:v 3 bear-mpeg2.ts ||
    print "Encoding bear-mpeg2.ts failed"
fi

# Prints the first few frames whose MD5s differ between two framemd5 files.
show_differences() {
  local -a software gpu
  software=("${(@f)$(<$1)}")
  gpu=("${(@f)$(<$2)}")
  local i shown=0
  for (( i = 1; i <= ${#software} && shown < 3; i++ )); do
    [[ $software[i] == \#* || $software[i] == "$gpu[i]" ]] && continue
    print "  software: $software[i]"
    print "  VA-API:   $gpu[i]"
    shown=$((shown + 1))
  done
}

# check CLIP GPU-FORMAT COMPARED-FORMAT exact|psnr
check() {
  local clip=$1 gpu=$2 compared=$3 how=$4
  if ! $ff -hide_banner -loglevel error -i $clip -map 0:v:0 -pix_fmt $compared \
      -f framemd5 -y $clip.software.md5; then
    print "$clip: the software decode failed"
    failures=$((failures + 1))
    return
  fi
  if ! $ff -hide_banner -loglevel error -hwaccel vaapi -hwaccel_output_format vaapi -i $clip \
      -map 0:v:0 -vf hwdownload,format=$gpu,format=$compared \
      -f framemd5 -y $clip.vaapi.md5 2> $clip.vaapi.log; then
    print "$clip: the VA-API decode failed:"
    cat $clip.vaapi.log
    failures=$((failures + 1))
    return
  fi

  local frames=$(grep -c -v '^#' $clip.vaapi.md5)
  local expected=$(grep -c -v '^#' $clip.software.md5)
  if [[ $frames != $expected ]]; then
    print "$clip: $frames frames on the GPU, $expected in software"
    failures=$((failures + 1))
    return
  fi

  if [[ $how == exact ]]; then
    if cmp -s $clip.software.md5 $clip.vaapi.md5; then
      print "$clip: $frames frames, identical"
    else
      print "$clip: $frames frames on the GPU, which differ from the software decode's:"
      show_differences $clip.software.md5 $clip.vaapi.md5
      failures=$((failures + 1))
    fi
    return
  fi

  # Both decodes at once, the GPU's as the first input and the software's as the second, and the
  # PSNR of each frame of one against the other.
  # Braced, since zsh reads $compared[gpu] as a subscript.
  local graph="[0:v:0]hwdownload,format=${gpu},format=${compared}[gpu];"
  graph+="[1:v:0]format=${compared}[software];[gpu][software]psnr"
  if ! $ff -hide_banner -nostats -hwaccel vaapi -hwaccel_output_format vaapi -i $clip -i $clip \
      -filter_complex $graph -f null - 2> $clip.psnr.log; then
    print "$clip: comparing the decodes failed:"
    tail -n 5 $clip.psnr.log
    failures=$((failures + 1))
    return
  fi
  local line=$(grep 'PSNR y:' $clip.psnr.log)
  local average=${${line##*average:}%% *} lowest=${${line##*min:}%% *}
  local rounded="$(printf %.1f $average) dB on average"
  if [[ -z $line ]]; then
    print "$clip: the comparison reported no PSNR"
    failures=$((failures + 1))
  elif [[ $lowest == inf ]]; then
    print "$clip: $frames frames, identical"
  elif (( lowest >= MINIMUM_PSNR )); then
    print "$clip: $frames frames within $MINIMUM_PSNR dB of the software decode's:" \
      "$rounded, $(printf %.1f $lowest) dB at worst"
  else
    print "$clip: $frames frames, the worst $(printf %.1f $lowest) dB from the software" \
      "decode's ($rounded), under $MINIMUM_PSNR dB"
    failures=$((failures + 1))
  fi
}

check bear-1280x720.mp4 nv12 yuv420p exact
check bear-1280x720-hevc.mp4 nv12 yuv420p exact
check bear-1280x720-hevc-10bit.mp4 p010 yuv420p10le exact
check bear-vp9.webm nv12 yuv420p exact
check bear-320x240-vp9_profile2.webm p010 yuv420p10le exact
check bear-mpeg2.ts nv12 yuv420p psnr

print "$failures failure(s)"
exit $failures
