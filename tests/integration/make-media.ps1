# Generates the media fixtures (tests/media, not in Git). Synthetic test patterns only.
# The official CEF build has no H.264/AAC decoders, so playback tests use WebM (VP9 + Opus);
# the HLS fixture is used with a fetch-based stand-in for a player.
$ErrorActionPreference = 'Stop'
$m = Join-Path (Split-Path $PSScriptRoot -Parent) 'media'
New-Item -ItemType Directory -Force $m, "$m\hls" | Out-Null
if (-not (Test-Path "$m\video.webm")) {
  ffmpeg -hide_banner -loglevel error -y -f lavfi -i "testsrc2=size=640x360:rate=25" -f lavfi -i "sine=frequency=440" -t 240 `
    -c:v libvpx-vp9 -b:v 1200k -minrate 1200k -maxrate 1200k -deadline realtime -cpu-used 8 -g 50 -c:a libopus -b:a 64k -cues_to_front 1 "$m\video.webm"
}
if (-not (Test-Path "$m\audio.ogg")) {
  ffmpeg -hide_banner -loglevel error -y -f lavfi -i "sine=frequency=330" -t 30 -c:a libopus -b:a 64k "$m\audio.ogg"
}
if (-not (Test-Path "$m\hls\index.m3u8")) {
  ffmpeg -hide_banner -loglevel error -y -f lavfi -i "testsrc2=size=640x360:rate=25" -t 80 -c:v libx264 -preset veryfast -b:v 900k -g 50 `
    -hls_time 4 -hls_playlist_type vod -hls_segment_filename "$m\hls\seg%03d.ts" "$m\hls\index.m3u8"
}
Get-ChildItem $m -Recurse -File | ForEach-Object { '{0,10:N0}  {1}' -f $_.Length, $_.FullName.Substring($m.Length + 1) }
