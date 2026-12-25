#!/usr/bin/env bash
# Build pryond on the host and verify recursive DT_NEEDED library discovery and
# loading across single-file 6.5.7.5 dumps, multi-library 6.5.7.4 dumps and
# newer Fire OS dumps that link extra libraries such as libacenna_client.so and
# libace_common.so without LD_LIBRARY_PATH or DT_RUNPATH.
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SCRATCH_BASE="/mnt/dev/scratchpad-gemini/lineageos-echo-kiosk-satellite"
if [[ -d /mnt/dev ]]; then
  mkdir -p "$SCRATCH_BASE"
  WORK="$(mktemp -d -p "$SCRATCH_BASE" test-pryond.XXXXXX)"
else
  WORK="$(mktemp -d)"
fi
PID=""
cleanup() {
  [[ -n "$PID" ]] && kill "$PID" 2>/dev/null || true
  rm -rf "$WORK"
}
trap cleanup EXIT

fail() { echo "FAIL: $*" >&2; exit 1; }

JSONCPP_DIR=""
if [[ -f /usr/include/json/json.h ]]; then
  JSON_CXXFLAGS=()
  JSON_LDFLAGS=(-ljsoncpp)
elif [[ -f /usr/include/jsoncpp/json/json.h ]]; then
  JSON_CXXFLAGS=(-I/usr/include/jsoncpp)
  JSON_LDFLAGS=(-ljsoncpp)
else
  TREE="${LINEAGE_TREE:-$REPO_ROOT/workspace/lineage-18.1}"
  JSONCPP_DIR="$TREE/external/jsoncpp"
  [[ -f "$JSONCPP_DIR/include/json/json.h" ]] || fail "jsoncpp headers not found"
  JSON_CXXFLAGS=(-I"$JSONCPP_DIR/include")
  JSON_LDFLAGS=("$JSONCPP_DIR/src/lib_json/json_reader.cpp" "$JSONCPP_DIR/src/lib_json/json_value.cpp" "$JSONCPP_DIR/src/lib_json/json_writer.cpp")
fi

g++ -O2 -Wall -Werror "${JSON_CXXFLAGS[@]}" \
  "$REPO_ROOT/common/pryond/pryond.cpp" "${JSON_LDFLAGS[@]}" \
  -ldl -lpthread -o "$WORK/pryond"

PDIR="$WORK/pryon"
CDIR="$WORK/cache"
SOCK="$WORK/pryond.sock"
LOG="$WORK/pryond.err"
mkdir -p "$PDIR/lib" "$PDIR/models/alexa-en-US" "$CDIR"

cat >"$PDIR/locales.txt" <<'EOF'
en-US alexa-en-US
EOF
cat >"$PDIR/models/alexa-en-US/pryon.manifest" <<'EOF'
{}
EOF
cat >"$PDIR/models/alexa-en-US/words.shrunk.txt" <<'EOF'
<eps> 0
ALEXA 1
STOP 2
EOF
cat >"$PDIR/models/alexa-en-US/kw.cfg.json" <<'EOF'
{"keyword-orchestra":{"keyword-spotters":[
  {"name":"ALEXA","spotter":{"classification-thresholds":{"accept-threshold":0.923,"notify-threshold":0.5}}},
  {"name":"STOP","spotter":{"classification-thresholds":{"accept-threshold":0.55,"notify-threshold":0.4}}}
]}}
EOF
cat >"$PDIR/models/alexa-en-US/op.cfg.json" <<'EOF'
{"sleep":{"rules":[{"name":"ALEXA","next":"awake"}]}}
EOF

PRYOND_DIR="$PDIR" PRYOND_CACHE="$CDIR" PRYOND_SOCKET="$SOCK" "$WORK/pryond" 2>"$LOG" &
PID=$!
for _ in $(seq 1 40); do
  [[ -S "$SOCK" ]] && break
  sleep 0.05
done
[[ -S "$SOCK" ]] || fail "pryond socket did not appear"

status_json() {
  PRYOND_SOCKET="$SOCK" "$WORK/pryond" status
}

start_session() {
  python3 - "$SOCK" <<'PY'
import socket, struct, sys
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.connect(sys.argv[1])
f = s.makefile("rb")
hello = f.readline().decode().strip()
s.sendall(b"S" + struct.pack("<I", 0))
reply = f.readline().decode().strip()
print(reply)
s.close()
PY
}

# 1. Empty /data/pryon/lib reports libpryon.so missing.
S1="$(status_json)"
grep -Fq '"available":false' <<<"$S1" || fail "empty lib dir should not be available: $S1"
grep -Fq '"missing":["libpryon.so"]' <<<"$S1" || fail "empty lib dir did not report libpryon.so: $S1"

# 2. Corrupt non-ELF libpryon.so reports libpryon.so missing instead of available:true.
printf 'not-an-elf-binary' >"$PDIR/lib/libpryon.so"
S2="$(status_json)"
grep -Fq '"available":false' <<<"$S2" || fail "corrupt libpryon.so should not be available: $S2"
grep -Fq '"missing":["libpryon.so"]' <<<"$S2" || fail "corrupt libpryon.so not flagged: $S2"

# 3. Build a 4-level transitive DT_NEEDED chain with no RPATH/RUNPATH:
#    libpryon.so -> libNeMoRt.so -> libacenna_client.so -> libace_common.so
mkdir -p "$WORK/src"
cat >"$WORK/src/ace_common.c" <<'EOF'
int ace_common_val(void) { return 7; }
EOF
cat >"$WORK/src/acenna_client.c" <<'EOF'
extern int ace_common_val(void);
int acenna_client_val(void) { return ace_common_val() * 3; }
EOF
cat >"$WORK/src/nemort.c" <<'EOF'
extern int acenna_client_val(void);
int nemort_val(void) { return acenna_client_val() + 1; }
EOF
cat >"$WORK/src/pryon.c" <<'EOF'
#include <stdint.h>
extern int nemort_val(void);
struct PryonFormat {
    int32_t encoding, sampleRate, bitsPerSample, numChannels;
    int32_t channelTypes[32];
};
int PryonApi_SetLoggingCallback(void (*cb)(int, const char*, const char*)) { (void)cb; return 0; }
int PryonApi_SetEnumeratedResultCallback(void (*cb)(const char*, void*)) { (void)cb; return 0; }
int PryonModelSet_New(const char* id, const char* manifest, const char* extra) {
    (void)id; (void)manifest; (void)extra;
    return nemort_val() == 22 ? 0 : 1;
}
int PryonModelSet_Delete(const char* id) { (void)id; return 0; }
void PryonDecoder_NewPryonMultichannelAudioFormat_Default(struct PryonFormat* f) {
    f->sampleRate = 16000;
}
int PryonDecoder_NewSpotterAudioDecoder(const char* d, const char* m, const char* t,
                                        struct PryonFormat f, const char* cfg) {
    (void)d; (void)m; (void)t; (void)f; (void)cfg;
    return nemort_val() == 22 ? 0 : 1;
}
int PryonDecoder_Delete(const char* d) { (void)d; return 0; }
int PryonDecoder_PushAudioEventSamples(const char* d, uint64_t idx, const int16_t* pcm, uint32_t n) {
    (void)d; (void)idx; (void)pcm; (void)n; return 0;
}
int PryonDecoder_PushClientEvents(const char* d, const void* e, uint32_t n) {
    (void)d; (void)e; (void)n; return 0;
}
int PryonDecoder_SessionEnd(const char* d) { (void)d; return 0; }
EOF

gcc -shared -fPIC -Wl,--no-as-needed -Wl,-soname,libace_common.so \
  "$WORK/src/ace_common.c" -o "$WORK/src/libace_common.so"
gcc -shared -fPIC -Wl,--no-as-needed -Wl,-soname,libacenna_client.so \
  "$WORK/src/acenna_client.c" -L"$WORK/src" -lace_common -o "$WORK/src/libacenna_client.so"
gcc -shared -fPIC -Wl,--no-as-needed -Wl,-soname,libNeMoRt.so \
  "$WORK/src/nemort.c" -L"$WORK/src" -lacenna_client -o "$WORK/src/libNeMoRt.so"
gcc -shared -fPIC -Wl,--no-as-needed -Wl,-soname,libpryon.so \
  "$WORK/src/pryon.c" -L"$WORK/src" -lNeMoRt -o "$WORK/src/libpryon.so"

# Install all except libace_common.so first: missing_libs() must catch it transitively.
cp "$WORK/src/libpryon.so" "$WORK/src/libNeMoRt.so" "$WORK/src/libacenna_client.so" "$PDIR/lib/"
S3="$(status_json)"
grep -Fq '"available":false' <<<"$S3" || fail "missing transitive libace_common.so should be unavailable: $S3"
grep -Fq '"missing":["libace_common.so"]' <<<"$S3" || fail "did not report missing libace_common.so: $S3"

R3="$(start_session)"
grep -Fq '"event":"error"' <<<"$R3" || fail "expected start error when libace_common.so missing: $R3"
grep -Fq 'libace_common.so' <<<"$R3" || fail "error message did not name libace_common.so: $R3"
grep -Fq 'E/pryond:' "$LOG" || fail "load failure was not written to ALOGE"

# 4. Install libace_common.so (plus a bogus libc.so.6 file that must be ignored)
#    and verify live recovery without restarting pryond.
cp "$WORK/src/libace_common.so" "$PDIR/lib/"
printf 'bogus-foreign-libc' >"$PDIR/lib/libc.so.6"

S4="$(status_json)"
grep -Fq '"available":true,"missing":[]' <<<"$S4" || fail "expected available:true once libace_common.so is present: $S4"

R4="$(start_session)"
grep -Fq '{"event":"started","models":["alexa-en-US"]}' <<<"$R4" || fail "failed to start transitive chain without LD_LIBRARY_PATH: $R4"

# 5. Restart pryond against a self-contained single-file libpryon.so (6.5.7.5 style).
kill "$PID"
wait "$PID" 2>/dev/null || true
PID=""
rm -f "$PDIR/lib"/*.so "$SOCK"

sed 's/nemort_val()/22/g; s/extern int nemort_val(void);//' "$WORK/src/pryon.c" >"$WORK/src/pryon_mono.c"
gcc -shared -fPIC -Wl,-soname,libpryon.so "$WORK/src/pryon_mono.c" -o "$PDIR/lib/libpryon.so"

PRYOND_DIR="$PDIR" PRYOND_CACHE="$CDIR" PRYOND_SOCKET="$SOCK" "$WORK/pryond" 2>>"$LOG" &
PID=$!
for _ in $(seq 1 40); do
  [[ -S "$SOCK" ]] && break
  sleep 0.05
done

S5="$(status_json)"
grep -Fq '"available":true,"missing":[]' <<<"$S5" || fail "single-file libpryon.so not available: $S5"
R5="$(start_session)"
grep -Fq '{"event":"started","models":["alexa-en-US"]}' <<<"$R5" || fail "single-file libpryon.so failed to start: $R5"

echo "PASS pryond"
