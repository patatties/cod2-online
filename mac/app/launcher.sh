#!/bin/bash
# Call of Duty 2.app: CoD2 Online on a Mac with Apple silicon, natively on the Mach9 runtime (arm64 Wine + FEX + mtld3d,
# no Rosetta). This file is the app's executable (Contents/MacOS/Call of Duty 2); its source is cod2-online/mac/app/
# launcher.sh, built into the app by mac/app/build.py.
#
# The app holds no game files. The game is the Windows repack in Games/CoD2 Online next to the GamesMac folder this app is
# in (games/GamesMac/Call of Duty 2.app -> games/Games/CoD2 Online/CoD2Online.exe), otherwise in the games folder TwoFly.app
# finds. The manifest Contents/Resources/twofly.json (the format TwoFly reads too) names the runtime, environment and
# settings.
#   - First start: the runtime, once (about 115 MB, size and SHA-256 checked), into ~/Library/Application Support/TwoFly/
#     runtimes/<name>-<tag>, and its Windows environment prefix-<name> there with C:\TwoFly\Games -> the games folder: the
#     same files and locks as TwoFly's GamesMac helper, so TwoFly and this app share them. When that prefix has no CD key,
#     the one of TwoFly's own prefix is copied in (never logged or shown).
#   - Every start: CoD2Online.exe as on Windows (its updates, the prelauncher, then the game), with the manifest's
#     environment (TWOFLY_MAC=1: borderless at the display size) and settings. A small window says what happens until the
#     game shows its own; the app ends when the game's Wine session ends and says why when the game could not start.
#   - Updates: a newer manifest and launcher from the game's releases (listed in checksums.txt) are kept in
#     ~/Library/Application Support/TwoFly/gamesmac-cache and used from the next start; the app itself is never changed.
# Logs: ~/Library/Logs/TwoFly/cod2-app.log (this app), gamesmac-<id>.log (the game's Wine output).
#
# Tests: COD2APP_TESTMODE=1: messages only to the log and <logs>/cod2-app-messages.txt, the small window off screen
# (COD2APP_SHOT=<png> saves it once), no release check unless COD2APP_RELEASES=<URL or file:/// folder>, and these extras: a
# file:/// runtime named "test", COD2APP_ARGS (game arguments, space separated), COD2APP_GAME_ENV (extra NAME=VALUE lines
# for the game), COD2APP_KEY_FROM (the prefix whose CD key is copied), COD2APP_MACOS / COD2APP_ARCH (pretend another Mac).
# Always: TWOFLY_MAC_SUPPORT, TWOFLY_MAC_LOGS and TWOFLY_MAC_GAMES as for TwoFly.app. macOS /bin/bash 3.2.

set -u
contents="${COD2APP_CONTENTS:-$(cd "$(dirname "$0")/.." 2>/dev/null && pwd -P)}"
app="$(dirname "$contents")"
res="$contents/Resources"
title="Call of Duty 2"
icon="$res/AppIcon.icns"
support="${TWOFLY_MAC_SUPPORT:-$HOME/Library/Application Support/TwoFly}"
logs="${TWOFLY_MAC_LOGS:-$HOME/Library/Logs/TwoFly}"
testmode=""
[ "${COD2APP_TESTMODE:-}" = 1 ] && testmode=1
mkdir -p "$support" "$logs" 2>/dev/null
log="$logs/cod2-app.log"
if [ -f "$log" ] && [ "$(stat -f %z "$log" 2>/dev/null || echo 0)" -gt 1048576 ]; then mv -f "$log" "$log.old"; fi
say() { printf '%s %s\n' "$(date '+%Y-%m-%d %H:%M:%S')" "$*" >>"$log"; }
say "start: $title.app $(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$contents/Info.plist" 2>/dev/null) in $app${COD2APP_CACHED:+ (launcher $COD2APP_CACHED from a release)}, macOS $(sw_vers -productVersion 2>/dev/null) ($(uname -m))${testmode:+, test mode}"

work="$(mktemp -d "${TMPDIR:-/tmp/}cod2app.XXXXXX")" || exit 1
chmod 700 "$work"
pfile="$work/progress"
ppid_=""
held_lock=""
pidfile="$support/.cod2-app.pid"

# --- The small window: a Cocoa window through JavaScript for Automation; it closes when the game shows a window ----
# (Plain heredocs only: macOS /bin/bash 3.2 mis-parses a heredoc or a case inside $( ).)
progress() {  # progress <text> [percent|-1] [detail] [watch]: shows the window (once) and updates it
    printf 'text=%s\nprogress=%s\ndetail=%s\nwatch=%s\n' "$1" "${2:--1}" "${3:-}" "${4:-0}" >"$pfile.tmp" && mv -f "$pfile.tmp" "$pfile"
    if [ -z "$ppid_" ]; then
        /usr/bin/osascript -l JavaScript - "$pfile" "$title" "$icon" "$testmode" "${COD2APP_SHOT:-}" >>"$log" 2>&1 <<'EOF' &
ObjC.import('Cocoa');
ObjC.import('CoreGraphics');
ObjC.bindFunction('kill', ['int', ['int', 'int']]);
var file = '', win = null, label = null, detail = null, bar = null, shot = '', shotTaken = false, ticks = 0;
var spinning = null, watch = false, seen = {}, asked = {}, shownAt = 0, watchFrom = 0, offscreen = false, awake = null, playing = 0, covers = false;
function status() {
    var o = {};
    var s = $.NSString.stringWithContentsOfFileEncodingError(file, $.NSUTF8StringEncoding, null);
    if (!s || s.isNil()) return o;
    s.js.split('\n').forEach(function (l) { var i = l.indexOf('='); if (i > 0) o[l.slice(0, i)] = l.slice(i + 1); });
    return o;
}
function snapshot(path) {
    var v = win.contentView;
    var rep = v.bitmapImageRepForCachingDisplayInRect(v.bounds);
    v.cacheDisplayInRectToBitmapImageRep(v.bounds, rep);
    rep.representationUsingTypeProperties(4, $.NSDictionary.dictionary).writeToFileAtomically(path, true);
}
function gameWindow() {  // the process that shows the front-most normal window of the game's Wine session, 0 when none is on screen
    var list = ObjC.castRefToObject($.CGWindowListCopyWindowInfo(1 | 16, 0));
    var me = $.NSProcessInfo.processInfo.processIdentifier;
    for (var i = 0; i < list.count; i++) {
        var w = list.objectAtIndex(i);
        var owner = w.objectForKey('kCGWindowOwnerName'), layer = w.objectForKey('kCGWindowLayer');
        var pid = w.objectForKey('kCGWindowOwnerPID');
        if (!owner || owner.isNil() || (pid && !pid.isNil() && pid.intValue === me)) continue;
        if (layer && !layer.isNil() && layer.intValue !== 0) continue;
        var name = owner.js;
        if (/^wine|^mach9|\.exe$|cod2|call of duty/i.test(name)) {  // Mach9's Wine calls its windows' owner "Mach9"
            if (!seen[name]) { seen[name] = 1; console.log('game window: ' + name); }
            var b = w.objectForKey('kCGWindowBounds'), scr = $.NSScreen.screens;
            covers = false;
            for (var k = 0; b && !b.isNil() && k < scr.count; k++) {
                var f = scr.objectAtIndex(k).frame.size;
                if (b.objectForKey('Width').doubleValue >= f.width && b.objectForKey('Height').doubleValue >= f.height) covers = true;
            }
            return pid && !pid.isNil() ? pid.intValue : 0;
        }
    }
    return 0;
}
// macOS does not bring the game to the front by itself: this app is an agent (LSUIElement), so it is never the active app, and
// since macOS 14 an app that is not active may not take the front. This process may ask for it: until the game was active once.
function toFront(pid) {
    if (offscreen || asked[pid] === 'done') return;
    var a = $.NSRunningApplication.runningApplicationWithProcessIdentifier(pid), n = asked[pid] || 0;
    if (a.isNil() || a.active || n >= 10) { console.log('game process ' + pid + (n < 10 ? ' is active' : ' did not become active') + ' after ' + n + ' requests'); asked[pid] = 'done'; return; }
    a.activateWithOptions(1);
    asked[pid] = n + 1;
}
function tick() {
    var o = status();
    if (o.done === '1') { $.NSApplication.sharedApplication.terminate(null); return; }
    if (o.text !== undefined) label.stringValue = o.text;
    detail.stringValue = o.detail || '';
    var p = parseInt(o.progress, 10);
    if (isNaN(p) || p < 0) {
        if (spinning !== true) { bar.indeterminate = true; bar.startAnimation(null); spinning = true; }
    } else {
        if (spinning !== false) { bar.stopAnimation(null); bar.indeterminate = false; spinning = false; }
        bar.doubleValue = p;
    }
    ticks++;
    if (shot && !shotTaken && ticks >= 6) { try { snapshot(shot); } catch (e) {} shotTaken = true; }
    if (o.watch === '1') {  // out of view when the game shows a window (or after 20 s). Every new program of the session gets the front once, whenever it comes: the launcher, the prelauncher and, after PLAY, the game
        if (!watchFrom) watchFrom = ticks;
        if (playing && $.kill(playing, 0) !== 0) { console.log('game process ' + playing + ' ended'); playing = 0; }
        if (!playing && (ticks - watchFrom < 240 || ticks % 4 === 0)) {  // after a minute once a second will do
            try {
                var pid = gameWindow();
                if (pid) {
                    if (!shownAt) { shownAt = ticks; win.orderOut(null); }
                    toFront(pid);
                    // the game covers the screen and was active: nothing left to do until it ends, so ask the system nothing while it is played
                    if (covers && asked[pid] === 'done') { playing = pid; console.log('game process ' + pid + ' covers the screen'); }
                }
            } catch (e) {}
        }
        if (!shownAt && ticks - watchFrom === 80) win.orderOut(null);
    }
}
ObjC.registerSubclass({ name: 'CoD2AppTicker', methods: { 'tick:': { types: ['void', ['id']], implementation: function (t) {
    try { tick(); } catch (e) {} } } } });
function run(argv) {
    file = argv[0];
    offscreen = argv[3] === '1';
    shot = argv[4] || '';
    var app = $.NSApplication.sharedApplication;
    app.setActivationPolicy(1);  // accessory: no Dock icon of its own
    win = $.NSWindow.alloc.initWithContentRectStyleMaskBackingDefer($.NSMakeRect(0, 0, 460, 112), 1, 2, false);
    win.title = argv[1];
    win.releasedWhenClosed = false;
    var v = win.contentView;
    var img = $.NSImage.alloc.initWithContentsOfFile(argv[2]);
    if (img && !img.isNil()) {
        var iv = $.NSImageView.alloc.initWithFrame($.NSMakeRect(20, 24, 64, 64));
        iv.image = img;
        v.addSubview(iv);
    }
    label = $.NSTextField.labelWithString('');
    label.frame = $.NSMakeRect(100, 66, 340, 20);
    label.font = $.NSFont.systemFontOfSize(13);
    v.addSubview(label);
    bar = $.NSProgressIndicator.alloc.initWithFrame($.NSMakeRect(100, 44, 340, 16));
    bar.style = 0;
    bar.minValue = 0;
    bar.maxValue = 100;
    v.addSubview(bar);
    detail = $.NSTextField.labelWithString('');
    detail.frame = $.NSMakeRect(100, 18, 340, 18);
    detail.font = $.NSFont.systemFontOfSize(11);
    detail.textColor = $.NSColor.secondaryLabelColor;
    v.addSubview(detail);
    tick();
    if (offscreen) win.setFrameOrigin($.NSMakePoint(-20000, -20000)); else win.center;
    win.level = 3;  // floating: in view until the game shows its own window
    win.orderFrontRegardless;
    awake = $.NSProcessInfo.processInfo.beginActivityWithOptionsReason(0x00EFFFFF, 'waiting for the game window');  // no App Nap while the window is out of view
    var t = $.CoD2AppTicker.alloc.init;
    $.NSTimer.scheduledTimerWithTimeIntervalTargetSelectorUserInfoRepeats(0.25, t, 'tick:', null, true);
    app.run;
}
EOF
        ppid_=$!
    fi
}
progress_close() {
    [ -n "$ppid_" ] || return 0
    printf 'done=1\n' >"$pfile.tmp" && mv -f "$pfile.tmp" "$pfile"
    local i
    for i in 1 2 3 4 5 6 7 8; do kill -0 "$ppid_" 2>/dev/null || break; sleep 0.25; done
    kill "$ppid_" 2>/dev/null
    wait "$ppid_" 2>/dev/null
    ppid_=""
}
cleanup() {
    progress_close
    [ -n "$held_lock" ] && rm -rf "$held_lock"
    [ "$(cat "$pidfile" 2>/dev/null)" = "$$" ] && rm -f "$pidfile"
    rm -rf "$work"
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM

# A message for the player (test mode: only the log). alert <message> [<button> <URL it opens>]
alert() {
    say "message: $1"
    progress_close
    if [ -n "$testmode" ]; then printf '%s\n' "$1" >>"$logs/cod2-app-messages.txt"; return 0; fi
    /usr/bin/osascript - "$1" "${2:-}" "${3:-}" "$title" "$icon" >/dev/null 2>&1 <<'EOF'
on run argv
    set msg to item 1 of argv
    set extra to item 2 of argv
    set target to item 3 of argv
    set btns to {"OK"}
    if extra is not "" then set btns to {extra, "OK"}
    activate
    try
        set r to display dialog msg with title (item 4 of argv) buttons btns default button "OK" with icon ((POSIX file (item 5 of argv)) as alias)
    on error number n
        if n is -128 then return
        set r to display dialog msg with title (item 4 of argv) buttons btns default button "OK" with icon caution
    end try
    if extra is not "" and button returned of r is extra then open location target
end run
EOF
}
quit_with() { alert "$@"; exit 1; }

# --- Rules shared with TwoFly's GamesMac helper (gamesmac.sh) ------------------------------------------------------
runtime_source() {  # <name> -> the URL prefix the runtime may come from; nothing = unknown
    case "$1" in
        mach9) printf '%s' 'https://github.com/athei/mach9/releases/download/' ;;
        test) [ -n "$testmode" ] && printf '%s' 'file:///' ;;
    esac
}
env_allowed() {
    case "$1" in '' | [0-9]* | *[!A-Za-z0-9_]*) return 1 ;; esac
    local up
    up="$(printf '%s' "$1" | tr '[:lower:]' '[:upper:]')"
    case "$up" in
        WINEPREFIX | WINESERVER | WINELOADER | WINEDLLPATH | WINEARCH | WINEUSERNAME | PATH | HOME | USER | LOGNAME | SHELL | \
            TMPDIR | IFS | ENV | BASH_ENV | CDPATH | PS4 | SHELLOPTS | BASHOPTS | DYLD_* | LD_* | BASH_FUNC*) return 1 ;;
    esac
    return 0
}
version_at_least() {  # "27.2" >= "27": 0 (true) or 1
    local have="$1" need="$2" a b i
    for i in 1 2 3; do
        a="$(printf '%s' "$have" | cut -d. -f"$i")"
        b="$(printf '%s' "$need" | cut -d. -f"$i")"
        a="${a:-0}"
        b="${b:-0}"
        case "$a$b" in *[!0-9]*) return 1 ;; esac
        [ "$a" -gt "$b" ] && return 0
        [ "$a" -lt "$b" ] && return 1
    done
    return 0
}
version_newer() { [ "$1" != "$2" ] && version_at_least "$1" "$2"; }  # a > b
privacy_place() {  # the macOS privacy area a folder is in ("OneDrive", "iCloud Drive", ...) or nothing
    local d="$1" p
    case "$d" in
        "$HOME"/Library/CloudStorage/*)
            p="${d#"$HOME"/Library/CloudStorage/}"
            p="${p%%/*}"
            printf '%s' "${p%%-*}" ;;
        "$HOME/Library/Mobile Documents" | "$HOME/Library/Mobile Documents"/*) printf 'iCloud Drive' ;;
        "$HOME"/Downloads | "$HOME"/Downloads/*) printf 'the Downloads folder' ;;
        "$HOME"/Desktop | "$HOME"/Desktop/*) printf 'the Desktop folder' ;;
        "$HOME"/Documents | "$HOME"/Documents/*) printf 'the Documents folder' ;;
    esac
}
files_settings="x-apple.systempreferences:com.apple.preference.security?Privacy_FilesAndFolders"

# --- The manifest: read with JavaScript for Automation (a stock Mac has no python) into NAME=VALUE lines -------------
read_manifest() {
    /usr/bin/osascript -l JavaScript - "$1" 2>/dev/null <<'EOF'
ObjC.import('Foundation');
function run(argv) {
    var s = $.NSString.stringWithContentsOfFileEncodingError(argv[0], $.NSUTF8StringEncoding, null);
    if (!s || s.isNil()) return 'error=cannot read';
    var m;
    try { m = JSON.parse(s.js); } catch (e) { return 'error=not JSON'; }
    var out = [];
    function add(k, v) {
        if (v === undefined || v === null) return;
        v = String(v);
        if (/[\r\n\0]/.test(v)) { out.push('error=a line break in ' + k); return; }
        out.push(k + '=' + v);
    }
    var r = m.runtime || {}, u = m.update || {};
    add('schema', m.schema); add('type', m.type); add('id', m.id); add('title', m.title); add('version', m.version);
    add('runtime.name', r.name); add('runtime.tag', r.tag); add('runtime.url', r.url); add('runtime.sha256', r.sha256);
    add('runtime.size', r.size); add('runtime.min_macos', r.min_macos); add('runtime.arch', r.arch); add('runtime.wine', r.wine);
    add('exe', m.exe);
    (m.args || []).forEach(function (a) { add('arg', a); });
    Object.keys(m.env || {}).forEach(function (k) { add('env', k + '=' + m.env[k]); });
    if (m.settings && m.settings.env) {
        var vals = m.settings.values || {};
        add('settings', m.settings.env + '=' + Object.keys(vals).map(function (k) { return k + '=' + vals[k]; }).join(' '));
    }
    add('update.repo', u.repo); add('update.asset', u.asset); add('update.checksums', u.checksums); add('update.launcher', u.launcher);
    return out.join('\n');
}
EOF
}
load_manifest() {  # load_manifest <file>: fills the m_*, rt_* and up_* values; 1 when it is not usable
    local line key value src e
    m_schema="" m_type="" m_id="" m_version="" rt_name="" rt_tag="" rt_url="" rt_sha="" rt_size="" rt_min="" rt_arch=""
    rt_wine="" m_exe="" m_settings="" up_repo="" up_asset="" up_sums="" up_launcher="" m_error=""
    m_args=()
    m_envs=()
    while IFS= read -r line; do
        key="${line%%=*}"
        value="${line#*=}"
        [ "$key" = "$line" ] && continue
        case "$key" in
            error) m_error="$value" ;;
            schema) m_schema="$value" ;;
            type) m_type="$value" ;;
            id) m_id="$value" ;;
            version) m_version="$value" ;;
            runtime.name) rt_name="$value" ;;
            runtime.tag) rt_tag="$value" ;;
            runtime.url) rt_url="$value" ;;
            runtime.sha256) rt_sha="$(printf '%s' "$value" | tr '[:upper:]' '[:lower:]')" ;;
            runtime.size) rt_size="$value" ;;
            runtime.min_macos) rt_min="$value" ;;
            runtime.arch) rt_arch="$value" ;;
            runtime.wine) rt_wine="$value" ;;
            exe) m_exe="$value" ;;
            arg) m_args+=("$value") ;;
            env) m_envs+=("$value") ;;
            settings) m_settings="$value" ;;
            update.repo) up_repo="$value" ;;
            update.asset) up_asset="$value" ;;
            update.checksums) up_sums="$value" ;;
            update.launcher) up_launcher="$value" ;;
        esac
    done < <(read_manifest "$1")
    [ -z "$m_error" ] || { say "manifest $1: $m_error"; return 1; }
    [ "$m_schema" = 1 ] && [ "$m_type" = mac ] || { say "manifest $1: schema $m_schema, type $m_type"; return 1; }
    case "$m_id" in '' | *[!A-Za-z0-9._-]*) say "manifest $1: id $m_id"; return 1 ;; esac
    case "$m_version" in [0-9]*.[0-9]*.[0-9]*) ;; *) say "manifest $1: version $m_version"; return 1 ;; esac
    src="$(runtime_source "$rt_name")"
    [ -n "$src" ] || { say "manifest $1: unknown runtime $rt_name"; return 1; }
    case "$rt_url" in "$src"*) ;; *) say "manifest $1: runtime url $rt_url"; return 1 ;; esac
    case "$rt_url" in *[[:space:]]*) say "manifest $1: runtime url $rt_url"; return 1 ;; esac
    case "$rt_tag" in '' | *[!A-Za-z0-9._-]*) say "manifest $1: runtime tag $rt_tag"; return 1 ;; esac
    case "$rt_sha" in '' | *[!0-9a-f]*) say "manifest $1: runtime sha256"; return 1 ;; esac
    [ "${#rt_sha}" = 64 ] || { say "manifest $1: runtime sha256"; return 1; }
    case "$rt_size" in '' | *[!0-9]*) say "manifest $1: runtime size $rt_size"; return 1 ;; esac
    case "/$rt_wine/" in '//' | *'/../'*) say "manifest $1: runtime wine $rt_wine"; return 1 ;; esac
    case "$rt_wine" in /* | *[!A-Za-z0-9._/-]*) say "manifest $1: runtime wine $rt_wine"; return 1 ;; esac
    case "$m_exe" in /* | *:* | *'\'* | '') say "manifest $1: exe $m_exe"; return 1 ;; esac
    case "$m_exe" in *.[eE][xX][eE]) ;; *) say "manifest $1: exe $m_exe"; return 1 ;; esac
    for e in ${m_envs[@]+"${m_envs[@]}"} ${m_settings:+"$m_settings"}; do
        env_allowed "${e%%=*}" || { say "manifest $1: variable ${e%%=*} not allowed"; return 1; }
    done
    case "$up_asset$up_sums$up_launcher" in *[!A-Za-z0-9._-]*) say "manifest $1: update asset names"; return 1 ;; esac
    return 0
}

manifest="$res/twofly.json"
if ! load_manifest "$manifest"; then
    place="$(privacy_place "$app")"
    if [ "$m_error" = "cannot read" ] && [ -n "$place" ]; then
        quit_with "macOS does not let $title read its own files in $place. In System Settings > Privacy & Security > Files & Folders, allow \"$title\" for $place, then open $title again." \
            "Open Settings" "$files_settings"
    fi
    quit_with "This copy of $title is damaged (its manifest cannot be read). Copy it again from the GamesMac folder."
fi
bundled="$m_version"
# A newer manifest (and launcher) from the game's releases, kept by an earlier start, wins.
cache="$support/gamesmac-cache"
cached_json="$cache/$m_id.json"
cached_sh="$cache/$m_id.launcher.sh"
if [ -f "$cached_json" ]; then
    if load_manifest "$cached_json" && version_newer "$m_version" "$bundled"; then
        manifest="$cached_json"
        if [ -z "${COD2APP_CACHED:-}" ] && [ -f "$cached_sh" ] && /bin/bash -n "$cached_sh" 2>/dev/null; then
            say "launcher: handing over to the launcher of $m_version from the game's releases"
            progress_close
            rm -rf "$work"
            trap - EXIT
            COD2APP_CACHED="$m_version" COD2APP_CONTENTS="$contents" exec /bin/bash "$cached_sh" "$contents"
        fi
        say "manifest: $m_version from the game's releases (this app has $bundled)"
    else
        load_manifest "$manifest"
    fi
fi
say "manifest: $m_id $m_version, runtime $rt_name $rt_tag, exe $m_exe, args: ${m_args[*]:-none}"

# --- One at a time -------------------------------------------------------------------------------------------------
old="$(cat "$pidfile" 2>/dev/null)"
if [ -n "$old" ] && [ "$old" != "$$" ] && kill -0 "$old" 2>/dev/null && ps -p "$old" -o command= 2>/dev/null | grep -q "$title"; then
    say "already running (pid $old): nothing to do"
    trap - EXIT
    rm -rf "$work"
    exit 0
fi
printf '%s\n' "$$" >"$pidfile"

# --- This Mac ------------------------------------------------------------------------------------------------------
os="$(sw_vers -productVersion 2>/dev/null)"
arch=x86_64
[ "$(/usr/sbin/sysctl -n hw.optional.arm64 2>/dev/null)" = 1 ] && arch=arm64
if [ -n "$testmode" ]; then os="${COD2APP_MACOS:-$os}"; arch="${COD2APP_ARCH:-$arch}"; fi
if [ -n "$rt_arch" ] && [ "$rt_arch" != "$arch" ]; then
    quit_with "$title for Mac needs a Mac with Apple silicon (M1 or newer). On this Mac, play it through TwoFly."
fi
if ! version_at_least "$os" "$rt_min"; then
    quit_with "$title for Mac needs macOS $rt_min or newer; this Mac has macOS $os. Until then, play it through TwoFly."
fi

# --- The game ------------------------------------------------------------------------------------------------------
# Next to this app (GamesMac/../Games, as TwoFly reads the manifest), otherwise the games folder TwoFly.app finds: the shared
# OneDrive games folder, the folder of a TwoFly.exe Spotlight knows, ~/Games/TwoFly.
rel="${m_exe#../../}"
case "$rel" in Games/*) rel="${rel#Games/}" ;; *) quit_with "This copy of $title is damaged (its game path is unusable)." ;; esac
case "/$rel/" in *'/../'* | *'/./'* | *'//'*) quit_with "This copy of $title is damaged (its game path is unusable)." ;; esac
games=""
check_games() { [ -n "$1" ] && [ -f "$1/$rel" ] && games="$(cd "$1" && pwd -P)"; }
find_shared() {  # the folder of a TwoFly.exe that Spotlight knows, with the game in its Games folder
    local f d
    while IFS= read -r f; do
        d="$(dirname "$f")"
        case "$d" in
            *"/Library/Application Support/TwoFly"*) continue ;;
        esac
        if [ -f "$d/Games/$rel" ]; then check_games "$d/Games"; return; fi
    done < <(mdfind -name 'TwoFly.exe' 2>/dev/null)
    return 1
}
if [ -n "${TWOFLY_MAC_GAMES:-}" ]; then
    check_games "$TWOFLY_MAC_GAMES"
else
    check_games "$(dirname "$app")/../Games" || {
        for b in "$HOME"/Library/CloudStorage/OneDrive* "$HOME"/OneDrive*; do
            check_games "$b/games/Games" && break
            check_games "$b/Games/Games" && break
        done
    }
    [ -n "$games" ] || find_shared
    [ -n "$games" ] || check_games "$HOME/Games/TwoFly"
fi
if [ -z "$games" ]; then
    quit_with "Call of Duty 2 Online was not found. Keep $title in the GamesMac folder, next to the Games folder that holds \"CoD2 Online\"."
fi
exe_unix="$games/$rel"
real_dir="$(cd "$(dirname "$exe_unix")" && pwd -P)"
place="$(privacy_place "$real_dir")"
say "game: $exe_unix${place:+ (in $place)}"

# --- The runtime, once (the lock and files of TwoFly's helper) ----------------------------------------------------
rt_root="$support/runtimes"
rt_dir="$rt_root/$rt_name-$rt_tag"
wine="$rt_dir/$rt_wine"
wineserver="$(dirname "$wine")/wineserver"
mkdir -p "$rt_root"
lock="$rt_root/.$rt_name-$rt_tag.lock"
waited=0
until mkdir "$lock" 2>/dev/null; do  # another start (or TwoFly) is getting the same runtime
    holder="$(cat "$lock/pid" 2>/dev/null)"
    if [ -n "$holder" ] && ! kill -0 "$holder" 2>/dev/null; then rm -rf "$lock"; continue; fi
    progress "Waiting for the Apple Silicon runtime" -1 "Another start is getting it."
    waited=$((waited + 1))
    if [ "$waited" -gt 3600 ] || [ -n "$(find "$lock" -maxdepth 0 -mmin +60 2>/dev/null)" ]; then rm -rf "$lock"; fi
    sleep 1
done
held_lock="$lock"
printf '%s\n' "$$" >"$lock/pid"
first_start=""
if [ ! -x "$wine" ] || [ "$(cat "$rt_dir/.twofly-runtime" 2>/dev/null)" != "$rt_name $rt_tag $rt_sha" ]; then
    first_start=1
    need_kb=$(( rt_size / 1024 * 10 + 400000 ))
    free_kb="$(df -Pk "$rt_root" 2>/dev/null | awk 'NR == 2 { print $4 }')"
    if [ -n "$free_kb" ] && [ "$free_kb" -lt "$need_kb" ]; then
        quit_with "There is not enough free disk space for the Apple Silicon runtime of $title (about $(( need_kb / 1024 / 1024 + 1 )) GB is needed)."
    fi
    tmp="$rt_root/.$rt_name-$rt_tag.download"
    part="$rt_dir.partial"
    rm -rf "$tmp" "$part"
    mb=$(( rt_size / 1048576 ))
    say "runtime: downloading $rt_url ($rt_size bytes)"
    progress "Getting the Apple Silicon runtime (once)" 0 "0 of $mb MB"
    /usr/bin/curl -fL --retry 3 --connect-timeout 20 -sS -o "$tmp" "$rt_url" 2>>"$log" &
    cpid=$!
    while kill -0 "$cpid" 2>/dev/null; do
        got="$(stat -f %z "$tmp" 2>/dev/null || echo 0)"
        pct=$(( got * 100 / (rt_size > 0 ? rt_size : 1) ))
        [ "$pct" -gt 99 ] && pct=99
        progress "Getting the Apple Silicon runtime (once)" "$pct" "$(( got / 1048576 )) of $mb MB"
        sleep 1
    done
    wait "$cpid"
    code=$?
    got="$(stat -f %z "$tmp" 2>/dev/null || echo 0)"
    if [ "$code" != 0 ] || [ "$got" != "$rt_size" ]; then
        rm -f "$tmp"
        say "runtime: download failed: curl exit $code, $got of $rt_size bytes"
        quit_with "$title could not download its Apple Silicon runtime (about $mb MB, needed once). Check the internet connection, then open $title again."
    fi
    sha="$(shasum -a 256 "$tmp" | cut -d' ' -f1)"
    if [ "$sha" != "$rt_sha" ]; then
        rm -f "$tmp"
        say "runtime: SHA-256 $sha, expected $rt_sha"
        quit_with "The downloaded Apple Silicon runtime did not match its checksum. Open $title again to download it again."
    fi
    say "runtime: SHA-256 ok ($sha), unpacking"
    progress "Unpacking the Apple Silicon runtime (once)" -1 ""
    mkdir -p "$part"
    if ! /usr/bin/tar -xf "$tmp" -C "$part" >>"$log" 2>&1 || [ ! -x "$part/$rt_wine" ]; then
        rm -rf "$part" "$tmp"
        quit_with "The Apple Silicon runtime of $title could not be unpacked (see ~/Library/Logs/TwoFly/cod2-app.log)."
    fi
    rm -f "$tmp"
    printf '%s %s %s\n' "$rt_name" "$rt_tag" "$rt_sha" >"$part/.twofly-runtime"
    rm -rf "$rt_dir"
    mv "$part" "$rt_dir"
    say "runtime: $rt_name $rt_tag ready in $rt_dir"
fi
rm -rf "$lock"
held_lock=""

# --- Its Windows environment (prefix), once: the one TwoFly's helper uses -----------------------------------------
pfx="$support/prefix-$rt_name"
base=(HOME="$HOME" USER="${USER:-$(id -un)}" LOGNAME="${LOGNAME:-$(id -un)}" PATH=/usr/bin:/bin:/usr/sbin:/sbin
      TMPDIR="${TMPDIR:-/tmp/}" LANG="${LANG:-en_US.UTF-8}" WINEPREFIX="$pfx" WINEDEBUG=fixme-all)
[ -n "${__CF_USER_TEXT_ENCODING:-}" ] && base+=(__CF_USER_TEXT_ENCODING="$__CF_USER_TEXT_ENCODING")
if [ ! -f "$pfx/.twofly-ready" ]; then
    first_start=1
    progress "Setting up Windows for $title (once)" -1 "This takes about half a minute."
    say "prefix: creating $pfx"
    t0=$(date +%s)
    mkdir -p "$pfx"
    env -i "${base[@]}" "$wine" wineboot --init >>"$log" 2>&1
    [ -x "$wineserver" ] && env -i "${base[@]}" "$wineserver" -w >>"$log" 2>&1
    [ -f "$pfx/system.reg" ] || quit_with "Windows could not be set up for $title (see ~/Library/Logs/TwoFly/cod2-app.log)."
    touch "$pfx/.twofly-ready"
    say "prefix: ready in $(( $(date +%s) - t0 )) s"
fi
mkdir -p "$pfx/drive_c/TwoFly"
if [ -L "$pfx/drive_c/TwoFly/Games" ] || [ ! -e "$pfx/drive_c/TwoFly/Games" ]; then ln -sfn "$games" "$pfx/drive_c/TwoFly/Games"; fi

# The CD key: when this prefix has none, the one of TwoFly's own (Rosetta) prefix, where the game keeps it (HKLM, and the
# prelauncher's VirtualStore copy in HKCU). reg.exe imports it from a private .reg file in this prefix's C:\TwoFly that is
# deleted right after: the key is never on a command line, in a log or on screen.
key_into_prefix() {
    local from="$support/prefix" f n=0 c kind root inprefix="$pfx/drive_c/TwoFly/cod2-key.reg"
    local keyawk='
        /^\[/ { sec = $0; sub(/\][^]]*$/, "", sec); sub(/^\[/, "", sec); next }
        /^"codkey"="[A-Za-z0-9-]*"$/ { printf "[%s\\%s]\r\n%s\r\n\r\n", root, sec, $0 >> out; count++ }
        END { print count + 0 }'
    [ -n "$testmode" ] && from="${COD2APP_KEY_FROM:-$from}"
    if grep -q '^"codkey"=' "$pfx/system.reg" "$pfx/user.reg" 2>/dev/null; then return 0; fi
    [ -f "$from/system.reg" ] || [ -f "$from/user.reg" ] || return 0
    rm -f "$inprefix"
    ( umask 077; printf 'REGEDIT4\r\n\r\n' >"$inprefix" )
    for kind in system user; do
        f="$from/$kind.reg"
        [ -f "$f" ] || continue
        root=HKEY_LOCAL_MACHINE
        [ "$kind" = user ] && root=HKEY_CURRENT_USER
        # Wine's files: [Software\\Wow6432Node\\Activision\\Call of Duty 2] 1734567890, then "codkey"="...". The section
        # goes out as written (sed below makes \\ a single \), the value line unchanged.
        c="$(awk -v root="$root" -v out="$inprefix" "$keyawk" "$f" 2>/dev/null)"
        case "$c" in '' | *[!0-9]*) c=0 ;; esac
        n=$(( n + c ))
    done
    if [ "$n" -gt 0 ]; then
        /usr/bin/sed -i '' '/^\[HKEY_/ s/\\\\/\\/g' "$inprefix"
        env -i "${base[@]}" "$wine" reg import 'C:\TwoFly\cod2-key.reg' >/dev/null 2>&1
        [ -x "$wineserver" ] && env -i "${base[@]}" "$wineserver" -w >/dev/null 2>&1
        if grep -q '^"codkey"=' "$pfx/system.reg" "$pfx/user.reg" 2>/dev/null; then
            say "CD key: copied from TwoFly's prefix ($n value(s))"
        else
            say "CD key: could not be copied from TwoFly's prefix"
        fi
    fi
    rm -f "$inprefix"
}
key_into_prefix

# --- Start it, as on Windows ------------------------------------------------------------------------------------
game_log="$logs/gamesmac-$m_id.log"
[ -f "$game_log" ] && mv -f "$game_log" "$game_log.old"
win_exe="C:\\TwoFly\\Games\\$(printf '%s' "$rel" | tr '/' '\\')"
envs=(${m_envs[@]+"${m_envs[@]}"})
[ -n "$m_settings" ] && envs+=("$m_settings")
args=(${m_args[@]+"${m_args[@]}"})
if [ -n "$testmode" ]; then
    if [ -n "${COD2APP_ARGS:-}" ]; then
        IFS=' ' read -r -a extra <<<"$COD2APP_ARGS"
        args+=(${extra[@]+"${extra[@]}"})
    fi
    while IFS= read -r line; do
        [ -n "$line" ] && envs+=("$line")
    done <<<"${COD2APP_GAME_ENV:-}"
fi
hint=""
[ -n "$place" ] && [ ! -f "$pfx/.twofly-read-ok" ] && hint="If macOS asks about access for \"wine\", choose Allow."
progress "Starting $title" -1 "$hint" 1
say "start: $win_exe ${args[*]:-} (output in $game_log)${first_start:+, first start}"
t_start=$(date +%s)
(
    cd "$(dirname "$exe_unix")" || exit 1
    exec env -i "${base[@]}" ${envs[@]+"${envs[@]}"} "$wine" "$win_exe" ${args[@]+"${args[@]}"}
) >>"$game_log" 2>&1 &
gpid=$!

# Newer manifest and launcher from the game's releases, for the next start (in the background; checked, data only).
refresh() {
    [ -n "$up_repo" ] && [ -n "$up_asset" ] && [ -n "$up_sums" ] || return 0
    local from="https://github.com/$up_repo/releases/latest/download" have="$m_version" sha
    if [ -n "$testmode" ]; then from="${COD2APP_RELEASES:-}"; [ -n "$from" ] || return 0; fi
    local new="$work/release.json" sums="$work/checksums.txt" sh="$work/release.launcher.sh"
    /usr/bin/curl -fsSL --max-time 30 -o "$sums" "$from/$up_sums" 2>/dev/null || return 0
    /usr/bin/curl -fsSL --max-time 30 -o "$new" "$from/$up_asset" 2>/dev/null || return 0
    sha="$(shasum -a 256 "$new" | cut -d' ' -f1)"
    if ! tr -d '\r' <"$sums" | grep -qiE "^$sha [ *]?$up_asset\$"; then say "release: $up_asset is not in $up_sums, not used"; return 0; fi
    load_manifest "$new" && version_newer "$m_version" "$have" || return 0
    local launcher_ok=""
    if [ -n "$up_launcher" ] && /usr/bin/curl -fsSL --max-time 30 -o "$sh" "$from/$up_launcher" 2>/dev/null; then
        sha="$(shasum -a 256 "$sh" | cut -d' ' -f1)"
        if tr -d '\r' <"$sums" | grep -qiE "^$sha [ *]?$up_launcher\$" && /bin/bash -n "$sh" 2>/dev/null; then launcher_ok=1; fi
    fi
    mkdir -p "$cache" || return 0
    if [ -n "$launcher_ok" ]; then cp -f "$sh" "$cached_sh.tmp" && mv -f "$cached_sh.tmp" "$cached_sh"; else rm -f "$cached_sh"; fi
    cp -f "$new" "$cached_json.tmp" && mv -f "$cached_json.tmp" "$cached_json"
    say "release: $m_id $m_version kept for the next start${launcher_ok:+ (with its launcher)}"
}
refresh &

# The app stays until the Wine session ends. The small window is out of view by then (see tick), but its process stays too and
# brings each program of the session to the front: this first exe ends as soon as it has opened the prelauncher, and the game
# only comes when the player presses PLAY there.
wait "$gpid"
code=$?
say "$win_exe ended with $code after $(( $(date +%s) - t_start )) s; waiting for the rest of its Wine session"
[ -x "$wineserver" ] && env -i "${base[@]}" "$wineserver" -w >/dev/null 2>&1
progress_close
secs=$(( $(date +%s) - t_start ))
if [ "$code" != 0 ] && [ "$secs" -lt 180 ]; then
    # Wine could not open the game (Mach9: "Application could not be started ... ShellExecuteEx failed"; Wine: c0000022).
    # This app may read the file and Wine may not: macOS refused Wine (Don't Allow when it asked; answering takes time).
    if grep -qiE 'c0000022|ShellExecuteEx failed|could not be started' "$game_log" 2>/dev/null; then
        if [ ! -r "$exe_unix" ]; then
            quit_with "$title may not read the game (access denied): $real_dir. Check that folder's permissions."
        elif [ -n "$place" ]; then
            say "failed: macOS did not allow wine for $place"
            quit_with "macOS does not let \"wine\" read the game in $place. In System Settings > Privacy & Security > Files & Folders, allow \"wine\" for $place, then open $title again." \
                "Open Settings" "$files_settings"
        fi
    fi
    if [ "$secs" -lt 10 ]; then
        quit_with "$title stopped right after it started (exit code $code). The details are in ~/Library/Logs/TwoFly/gamesmac-$m_id.log."
    fi
fi
: >"$pfx/.twofly-read-ok"
say "ended: exit code $code after $secs s"
wait 2>/dev/null
exit 0
