#!/bin/sh
# Generate a one-hour visual score with repeated audiovisual timing cues.
set -eu
output=${1:?Usage: make-film-fixture.sh OUTPUT.mp4 [SECONDS]}
seconds=${2:-3600}
case $seconds in
    ''|*[!0-9]*|0) echo "Duration must be a positive number of seconds." >&2; exit 2 ;;
esac
video="testsrc2=size=160x90:rate=12,hue=H=2*PI*t/60,drawbox=x=0:y=0:w=24:h=20:color=white:t=fill:enable='lt(mod(t,5),0.25)'"
audio="aevalsrc='if(lt(mod(t,5),0.25),0.60*sin(2*PI*880*t),0.07*sin(2*PI*(110+55*mod(floor(t/30),4))*t))':sample_rate=48000"
exec ffmpeg -hide_banner -loglevel warning -n \
    -f lavfi -i "$video" -f lavfi -i "$audio" -t "$seconds" \
    -map 0:v:0 -map 1:a:0 -c:v libx264 -pix_fmt yuv420p -preset ultrafast -crf 30 \
    -g 24 -bf 0 -threads:v 1 -c:a aac -ac 2 -b:a 48k -movflags +faststart \
    -metadata title="Solin Hour: a generated audiovisual test film" \
    -metadata comment="A white flash and an 880 Hz cue start together every five seconds." \
    "$output"
