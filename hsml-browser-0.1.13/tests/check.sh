#!/bin/sh
# Only a POSIX shell and ordinary Unix utilities are needed for this suite.
set -eu
browser=${1:-./hsml-browser}
case "$browser" in /*) ;; *) browser="$(pwd)/$browser";; esac
base=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
tmp=$(mktemp -d "${TMPDIR:-/tmp}/hsml-check.XXXXXXXX")
trap 'rm -rf "$tmp"' 0 HUP INT TERM
count=0
pass() { count=$((count+1)); printf 'ok %s - %s\n' "$count" "$1"; }
need() { if ! grep -F -q -- "$1" "$2"; then printf 'FAIL: missing %s\n' "$1" >&2; exit 1; fi; }
absent() { if grep -F -q -- "$1" "$2"; then printf 'FAIL: unexpected %s\n' "$1" >&2; exit 1; fi; }
reject() { if "$browser" "$@" > "$tmp/reject.out" 2> "$tmp/reject.err"; then printf 'FAIL: expected rejection: %s\n' "$*" >&2; exit 1; fi; }
"$browser" --version | grep -F 'HSML-browser 0.1.13 (early alpha - under development)' >/dev/null
pass version
"$browser" --dump --links "$base/examples/index.hsml" > "$tmp/out"
need 'Human Scale Markup Language' "$tmp/out"
need 'Left    Right' "$tmp/out"
need 'III. Preserve existing HTML.' "$tmp/out"
need '| spacer   | Restoration begun |' "$tmp/out"
need '<b>This markup is literal.</b>' "$tmp/out"
need '&copy; is also literal in xmp.' "$tmp/out"
need '[1] about.hsml' "$tmp/out"
need '[2] #end' "$tmp/out"
need '[Example image][3]' "$tmp/out"
pass 'example page, legacy tags, table and links'
"$browser" --dump --ansi "$base/examples/index.hsml" > "$tmp/ansi"
esc=$(printf '\033')
need "${esc}[0;38;2;0;0;128m" "$tmp/ansi"
need ';38;2;0;128;0m' "$tmp/ansi"
need ';9;38;2;0;0;128m' "$tmp/ansi"
absent '[0;5;' "$tmp/ansi"
"$browser" --dump --ansi --blink "$base/examples/index.hsml" > "$tmp/blink"
need '[0;5;38;2;0;0;128m' "$tmp/blink"
pass 'basefont, font, strike and reader-controlled blink'
cat > "$tmp/legacy.hsml" <<'HTML'
<HEAD><TITLE>hidden metadata</TITLE></HEAD>
<!--hidden comment-->
<P>One &amp; two &lt; three &#x41; &#66; &quot;four&quot;.</P>
<pre>a  b
  c</pre>
<ol type="a" reversed start="3"><li>three<li>two<li value="1">one</ol>
<DL><DT>word<DD>definition</DL>
<P>123456789012 <nobr>abc def</nobr></P>
<spacer type="vertical" size="32"><p>after</p>
<plaintext><b>literal rest</b> &amp;
HTML
"$browser" --dump --width 20 "$tmp/legacy.hsml" > "$tmp/out"
need 'One & two < three' "$tmp/out"
need 'B "four".' "$tmp/out"
need 'a  b' "$tmp/out"
need '  c' "$tmp/out"
need 'c. three' "$tmp/out"
need 'b. two' "$tmp/out"
need 'a. one' "$tmp/out"
need 'definition' "$tmp/out"
need 'abc def' "$tmp/out"
need '<b>literal rest</b>' "$tmp/out"
need '&amp;' "$tmp/out"
absent 'hidden metadata' "$tmp/out"
absent 'hidden comment' "$tmp/out"
pass 'entities, case-insensitive HTML, optional ends, lists, nobr and plaintext'
cat > "$tmp/excluded.hsml" <<'HTML'
<html><head><style>NEVER_STYLE</style></head><body>
<script>NEVER_SCRIPT</script><iframe>NEVER_FRAME</iframe>
<applet>NEVER_APPLET</applet><object>NEVER_OBJECT</object>
<p hidden>NEVER_HIDDEN</p>
<form><input type="hidden" value="NEVER_HIDDEN_VALUE"><input type="password" value="NEVER_PASSWORD"><input type="checkbox" checked><input placeholder="Name"><button>Submit</button></form>
<p>Visible</p><a href="javascript:alert(1)">Bad link</a>
</body></html>
HTML
"$browser" --dump "$tmp/excluded.hsml" > "$tmp/out"
absent 'NEVER_' "$tmp/out"
need 'Visible' "$tmp/out"
need '[********]' "$tmp/out"
need '[x]' "$tmp/out"
pass 'excluded active content, hidden fields, form controls'
# Escape bytes must never be emitted from untrusted source, including entities.
printf '<p>A\033]52;c;ZXZpbA==\007B &#27; &#x9b; C</p>' > "$tmp/control.hsml"
"$browser" --dump "$tmp/control.hsml" > "$tmp/out"
absent "$esc" "$tmp/out"
"$browser" --source "$tmp/control.hsml" > "$tmp/out"
absent "$esc" "$tmp/out"
pass 'terminal control bytes sanitized in render and source modes'
"$browser" --source "$base/examples/index.hsml" > "$tmp/out"
need '<basefont color="navy"' "$tmp/out"
"$browser" --source "$base/examples/index.hsml#end" > "$tmp/source-anchor"
cmp "$tmp/out" "$tmp/source-anchor"
"$browser" --dump "$base/examples/index.hsml#end" > "$tmp/out"
need 'End of test page.' "$tmp/out"
absent 'Restoration register' "$tmp/out"
pass 'source view and local fragment'
cat > "$tmp/table.hsml" <<'HTML'
<table border="1"><tr><td colspan="2"><a href="about.hsml">Complex cell link</a></td></tr></table>
HTML
"$browser" --dump --links "$tmp/table.hsml" > "$tmp/out"
absent '[table: linear view]' "$tmp/out"
need 'Complex cell link[1]' "$tmp/out"
need '[1] about.hsml' "$tmp/out"
pass 'colspan and cell links are rendered in grid'
printf 'Literal <b>plain</b>\n' > "$tmp/plain.txt"
"$browser" --dump "$tmp/plain.txt" > "$tmp/out"
need 'Literal <b>plain</b>' "$tmp/out"
reject 'file:///etc/passwd'
reject 'javascript:alert(1)'
reject "$tmp"
mkfifo "$tmp/fifo"
reject "$tmp/fifo"
printf 'a\000b' > "$tmp/nul.hsml"
reject "$tmp/nul.hsml"
pass 'plain text and unsafe schemes/nonregular/NUL file rejection'
# Deliberately excessive depth and source size.
awk 'BEGIN{for(i=0;i<110;i++)printf "<div>";print "deep"}' > "$tmp/deep.hsml"
reject "$tmp/deep.hsml"
"$browser" --source "$tmp/deep.hsml" > "$tmp/out"
need 'deep' "$tmp/out"
dd if=/dev/zero of="$tmp/large.hsml" bs=1024 count=2049 2>/dev/null
reject "$tmp/large.hsml"
pass 'resource limits and independent source inspection'
printf 'All %s shell checks passed.\n' "$count"
