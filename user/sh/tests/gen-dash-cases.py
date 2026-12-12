#!/usr/bin/env python3
"""Regenerate dash-cases.inc: the expected output of each snippet is
whatever /usr/bin/dash prints for it in the selftest fixture directory."""
import os, shutil, subprocess, sys

D = "/tmp/sh-glob-test"
FILES = ["1", "22", "abc", ".hidden", "]x", "st*r", "d/x.txt", "d/y.txt", "d/sub/z"]
CD = "cd " + D + "; "

SNIPPETS = [
    # pathname expansion
    "echo *", "echo [0-9]*", "echo ?", "echo ??", "echo [!0-9]*", "echo [^0-9]b*",
    "echo [[:digit:]]*", "echo [[:alpha:]]*", "echo [a-c]*", "echo [a\\-c]*",
    "echo []]x", "echo [!]]*", "echo [\\]]x", "echo [\\!1]*", "echo [\\^1]*",
    "echo .*", "echo .h*", "echo \\.h*", "echo *hidden", "echo [.]hidden",
    "echo d/*", "echo d/*/z", "echo */*.txt", "echo */", "echo d/s*/*",
    "echo d/sub/../*.txt", "echo nomatch*", "echo d/none/*", "echo [z]",
    "echo \"*\" '*' \\*", "echo \"[0-9]\"*", "echo st\\*r*", "echo \"st*\"*",
    "echo a\"*\"", "echo \"a\"* \"ab\"? \"1\"[0-9]",
    "p='*'; echo $p \"$p\" ${p}", "p='[0-9]*'; echo $p; echo \"$p\"",
    "v='2* abc z*'; for f in $v; do echo \"<$f>\"; done",
    "IFS=:; v='1*:2*'; echo $v",
    "echo $(echo '[0-9]*') \"$(echo '[0-9]*')\"",
    "echo `echo '[0-9]*'`",
    "for f in *; do echo \"[$f]\"; done",
    "echo /tmp/sh-glob-test/[0-9]*",
    "set -f; echo *; set +f; echo 1*", "set -o noglob; echo 1*; set +o noglob; echo 1*",
    "echo a\\ b \\q \"x y\"",
    # parameter trimming
    "f=/a/b/c.tar.gz; echo ${f#*/} ${f##*/} ${f%.*} ${f%%.*} ${f%/*} ${f%%/*}x",
    "f=/a/b/c.tar.gz; echo ${f#nomatch} ${f%nomatch} ${f#} ${f%}",
    "v=abc123; echo ${v%[0-9]*} ${v%%[0-9]*} ${v##*[a-z]} ${v#[a-c]}",
    "p='b*'; v=abc; echo ${v#${p}}", "p='a*'; v=abc; echo ${v#${p}} ${v##${p}}",
    "p='b*'; v=abc; echo ${v#a${p}} ${v#\"${p}\"} ${v##a$p}",
    "v=abc; echo ${v#$(echo a)} ${v%$(echo c)} ${v#`echo ab`}",
    "v='a}b'; echo ${v#a\\}} ${v#'a}'} ${v#\"a}\"}",
    "v='*x*'; echo ${v#\"*\"} ${v#\\*} ${v%\"*\"} ${v#*}",
    "f=a.b.c; echo \"${f%.*}\" \"<${none%x}>\" \"${f#a.}\"",
    "v=abc; p=b; echo ${v:-${p}} ${nope:-${p}x} ${nope:-\"${v#a}\"}",
    # case patterns
    "case a in \"*\") echo star;; a) echo a;; esac",
    "case '*' in \"*\") echo star;; esac",
    "case x in \\*) echo no;; *) echo other;; esac",
    "case ab in a\"*\") echo no;; a?) echo ab;; esac",
    "case b in [\\!a]) echo in;; *) echo out;; esac",
    "case '!' in [\\!a]) echo in;; *) echo out;; esac",
    "case a in [\\!a]) echo in;; *) echo out;; esac",
    "case b in [!a]) echo in;; *) echo out;; esac",
    "case ']' in []]) echo in;; esac", "case - in [a\\-c]) echo in;; *) echo out;; esac",
    "case b in [a\\-c]) echo in;; *) echo out;; esac",
    "case 'a b' in 'a b') echo sp;; esac", "case x in a|x) echo alt;; esac",
    "case '' in '') echo empty;; esac", "case foo in f*) echo pre;; esac",
    "case '[x' in '[x') echo br;; esac", "case a in [a-c]) echo r;; esac",
    "case 'a*' in a\\*) echo esc;; esac",
    "case b in [\\!-a]) echo in;; *) echo out;; esac",
    "case 0 in [\\!-a]) echo in;; *) echo out;; esac",
    "case Z in [A-\\]]) echo in;; *) echo out;; esac",
    "case Z in [\\]A-\\]]) echo in;; *) echo out;; esac",
    "case ']' in [\\]A-\\]]) echo in;; *) echo out;; esac",
    "case ']' in [\\]\\]]) echo in;; *) echo out;; esac",
    "case 0 in [x\\--a]) echo in;; *) echo out;; esac",
    "case '-' in [x\\--a]) echo in;; *) echo out;; esac",
    "case Z in [x\\--a]) echo in;; *) echo out;; esac",
    "case ']' in [x\\]-a]) echo in;; *) echo out;; esac",
    "case a in [x\\]-a]) echo in;; *) echo out;; esac",
    "case _ in [x\\]-a]) echo in;; *) echo out;; esac",
    "v=x}; echo ${v#?\"$(printf \"%s}\")\"}",
    "v=x}; echo ${v#?\"`printf \"%s}\"`\"}",
    # quoted metacharacters inside nested ${} and bracket expressions
    "v=xabc; p=x; echo ${v#${p:-\"}\"}}",
    "v=x}abc; p=x; echo ${v#${p:-\"}\"}}",
    "v='x}abc'; echo ${v#${nope:-x\"}\"}}",
    "v=x{abc; echo ${v#${nope:-\"{\"}} ${v#${nope:-x\"{\"}}",
    "v=x}abc; echo ${v%${nope:-\"}\"}} ${v#${nope:-'x}'}}",
    "v=abc}; echo ${v%%${nope:-\"}\"}} ${v%${nope:-\\}}}",
    "v=}abc; echo ${v##${nope:-\"}\"}} \"${v#${nope:-\"}\"}}\"",
    "v=xabc; echo ${nope:-${v#\"x\"}} ${nope:-\"${v#${nope:-\"x\"}}\"}",
    "v=a}c; echo \"${v:-\"}\"}\" ${nope:-\"a}\"}",
    "v=abc; echo ${v:+\"${nope:-\"}\"}\"}",
    "case '!' in [\\!\\-]) echo in;; *) echo out;; esac",
    "case '-' in [\\!\\-]) echo in;; *) echo out;; esac",
    "case a in [\\!\\-]) echo in;; *) echo out;; esac",
    "case '^' in [\\^\\-]) echo in;; *) echo out;; esac",
    "case a in [\\^\\-]) echo in;; *) echo out;; esac",
    "case '!' in [\\-\\!]) echo in;; *) echo out;; esac",
    "case a in [\\-\\!]) echo in;; *) echo out;; esac",
    "case '!' in [\\!\\!]) echo in;; *) echo out;; esac",
    "case a in [\\!\\!]) echo in;; *) echo out;; esac",
    "case '!' in [\"!\"-]) echo in;; *) echo out;; esac",
    "case a in [\"!\"-]) echo in;; *) echo out;; esac",
    "case '-' in ['!-']) echo in;; *) echo out;; esac",
    "case a in ['!-']) echo in;; *) echo out;; esac",
    "case '!' in [a\\!\\-]) echo in;; *) echo out;; esac",
    "case b in [a\\!\\-]) echo in;; *) echo out;; esac",
    "case '-' in [!\\-]) echo in;; *) echo out;; esac",
    "case a in [!\\-]) echo in;; *) echo out;; esac",
    "case '-' in [!-]) echo in;; *) echo out;; esac",
    "case a in [!-]) echo in;; *) echo out;; esac",
    "case '-' in [-]) echo in;; *) echo out;; esac",
    "case ']' in []-]) echo in;; *) echo out;; esac",
    "case '-' in []-]) echo in;; *) echo out;; esac",
    "case a in []-]) echo in;; *) echo out;; esac",
    "case ']' in [!]-]) echo in;; *) echo out;; esac",
    "case a in [!]-]) echo in;; *) echo out;; esac",
    "case '[' in [\\[\\-]) echo in;; *) echo out;; esac",
    "case a in [\\[\\-]) echo in;; *) echo out;; esac",
    "case '*' in [\\*\\!]) echo in;; *) echo out;; esac",
    "case '!' in [\\*\\!]) echo in;; *) echo out;; esac",
    "case a in [\\*\\!]) echo in;; *) echo out;; esac",
    "case '?' in [\"?\"\\!]) echo in;; *) echo out;; esac",
    "case a in [\"?\"\\!]) echo in;; *) echo out;; esac",
    "echo [\\!\\-]*", "echo [\\^\\-]*", "echo [\\!\\-1]*", "echo [\\-\\!]*", "echo [!\\-]*",
    "echo []-]*", "echo [!-]*", "echo [!]-]*",
    # test builtin
    "test '(' '!' ')'; echo $?", "test abc -eq 0 2>/dev/null; echo $?",
    "test 0 -eq abc 2>/dev/null; echo $?", "test ' 1' -eq 1; echo $?",
    "test +5 -eq 5; echo $?", "test -5 -lt 0; echo $?", "test 08 -eq 8; echo $?",
    "test 1.5 -eq 1 2>/dev/null; echo $?", "test '' -eq 0 2>/dev/null; echo $?",
    "[ -n x -o -n y ]; echo $?", "[ x -o -n y ]; echo $?", "[ x -a -n y ]; echo $?",
    "[ -n '' -o -n y ]; echo $?", "[ '' -o -n '' ]; echo $?",
    "[ x = x -o -n '' -a -z x ]; echo $?", "[ -z x -a -n y -o -n z ]; echo $?",
    "[ '' -o x -a y ]; echo $?", "[ -n x -a -n y -a -n z ]; echo $?",
    "[ 1 -eq 1 ]; echo $?", "[ 1 -ne 1 ]; echo $?",
    "[ ! ]; echo $?", "[ ! ! ]; echo $?", "[ -n ]; echo $?", "[ -z ]; echo $?",
    "[ ! x ]; echo $?", "[ ! '' ]; echo $?", "[ = = = ]; echo $?", "[ ! = x ]; echo $?",
    "[ \\( x \\) ]; echo $?", "[ \\( a \\) ]; echo $?",
    "[ \\( = \\) ]; echo $?", "test '(' = ')'; echo $?",
    "[ ! -n x ]; echo $?", "[ ! ! x ]; echo $?", "[ ! -d /tmp ]; echo $?",
    "[ \\( -d /tmp \\) ]; echo $?", "[ ! \\( x \\) ]; echo $?",
    "[ a = a -a b = b ]; echo $?", "[ a = b -o b = b ]; echo $?",
    "[ a = b -o b = b -a c = d ]; echo $?",
    "[ -d /tmp -a ! -e /nonexistent ]; echo $?",
    "[ \\( a = b -o b = b \\) -a ! c = d ]; echo $?",
    "[ x -a y ]; echo $?", "[ x -o '' ]; echo $?", "[ '' -a x ]; echo $?",
    "[ a b ] 2>/dev/null; echo $?", "[ -q x ] 2>/dev/null; echo $?",
    "[ -t 99 ]; echo $?", "[ -e /tmp ] && echo e",
    "[ /tmp -ef /tmp/. ]; echo $?",
    "[ -f * ] 2>/dev/null; echo $?", "[ 1 -eq 1 -a 2 -eq 2 ]; echo $?",
]

def main(out):
    os.environ["LC_ALL"] = "C"
    shutil.rmtree(D, ignore_errors=True)
    for f in FILES:
        p = os.path.join(D, f)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        open(p, "w").close()
    lines = []
    for s in SNIPPETS:
        script = CD + s + "\n"
        r = subprocess.run(["/usr/bin/dash", "-c", script], capture_output=True)
        def c(b):
            return '"' + "".join(
                {"\\": "\\\\", '"': '\\"', "\n": "\\n", "\t": "\\t"}.get(ch, ch)
                for ch in b.decode()) + '"'
        lines.append("\t{%s,%s,%d}," % (c(script.encode()), c(r.stdout), r.returncode))
    shutil.rmtree(D, ignore_errors=True)
    open(out, "w").write(
        "/* generated by gen-dash-cases.py from /usr/bin/dash; do not edit */\n"
        + "\n".join(lines) + "\n")

if __name__ == "__main__":
    main(sys.argv[1])
