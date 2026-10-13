"""Remove every comment from a Lua / Luau file.

usage: python -I tools/strip_comments.py <file> [<file> ...] [--compact] [--strip-directives] [-o OUT]

Writes <name>_nocomments<ext> next to each input (script.lua ->
script_nocomments.lua), or to OUT with -o (one input only). The input is never
modified.

It is a lexer, not a regex: `--` inside a string is not a comment, and a string
inside a comment is not a string. It knows short strings with their escapes
('...', "...", including \\z), long brackets ([[...]], [==[...]==]) for both
strings and comments, and Luau's backtick strings with `{...}` interpolation
(code, so comments, inside the braces).

Line numbers are kept: a removed block comment leaves the newlines it spanned
(or one space when it spanned none, so `a--[[x]]b` stays two tokens), and a
line comment leaves its line's newline. Whitespace left at the end of a line by
a removed comment is trimmed. So the output's line N is the input's line N,
and an error or a debugger line from one points at the other.

  --compact           also drop the lines that held nothing but comments
  --strip-directives  also remove Luau's `--!` directives (--!strict,
                      --!native, --!optimize 2, ...). They are kept by
                      default: they change how the file compiles.

The bytes are kept as they are (read and written as latin-1), and so are the
line endings.
"""
import argparse
import sys
from pathlib import Path


def long_bracket_level(text, at):
    """At text[at] == '[': the level of a long bracket opening there ([==[ -> 2), or -1."""
    i = at + 1
    while i < len(text) and text[i] == "=":
        i += 1
    if i < len(text) and text[i] == "[":
        return i - at - 1
    return -1


class Stripper:
    def __init__(self, text, strip_directives):
        self.text = text
        self.strip_directives = strip_directives
        self.out = []
        self.i = 0
        self.removed = 0
        self.comment_lines = set()  # 0-based output lines a removed comment touched
        self.line = 0

    def emit(self, s):
        self.out.append(s)
        self.line += s.count("\n")

    def run(self):
        text = self.text
        # a shebang line is not Lua
        if text.startswith("#!"):
            end = text.find("\n")
            end = len(text) if end < 0 else end
            self.emit(text[:end])
            self.i = end
        self.code(None)
        return "".join(self.out)

    # code until the end, or (inside an interpolation) until its closing brace
    def code(self, closing_brace):
        text = self.text
        depth = 0
        while self.i < len(text):
            c = text[self.i]
            if c == "-" and text.startswith("--", self.i):
                self.comment()
            elif c in "\"'":
                self.short_string(c)
            elif c == "`":
                self.backtick_string()
            elif c == "[" and long_bracket_level(text, self.i) >= 0:
                self.long_bracket(emit=True)
            elif closing_brace and c == "{":
                depth += 1
                self.emit(c)
                self.i += 1
            elif closing_brace and c == "}":
                if depth == 0:
                    return
                depth -= 1
                self.emit(c)
                self.i += 1
            else:
                # a run of ordinary characters at once
                j = self.i + 1
                while j < len(text) and text[j] not in "-\"'`[{}":
                    j += 1
                self.emit(text[self.i:j])
                self.i = j

    def comment(self):
        text = self.text
        start = self.i
        if not self.strip_directives and text.startswith("--!", start):
            end = text.find("\n", start)
            end = len(text) if end < 0 else end
            if text[start:end].rstrip("\r").startswith("--!") and len(text[start:end].strip()) > 3:
                self.emit(text[start:end])
                self.i = end
                return
        self.removed += 1
        self.comment_lines.add(self.line)
        self.i += 2
        if self.i < len(text) and text[self.i] == "[" and long_bracket_level(text, self.i) >= 0:
            body = self.long_bracket(emit=False)
            newlines = body.count("\n")
            if newlines:
                self.emit("\n" * newlines)
                for k in range(newlines + 1):
                    self.comment_lines.add(self.line - k)
            else:
                self.emit(" ")
            return
        # to the end of the line; a \r of a \r\n stays with the newline
        end = text.find("\n", self.i)
        end = len(text) if end < 0 else end
        if end > 0 and text[end - 1] == "\r":
            end -= 1
        self.i = end

    def short_string(self, quote):
        text = self.text
        j = self.i + 1
        while j < len(text):
            c = text[j]
            if c == "\\":
                # \z skips the whitespace after it, newlines included
                if j + 1 < len(text) and text[j + 1] == "z":
                    j += 2
                    while j < len(text) and text[j] in " \t\r\n\v\f":
                        j += 1
                    continue
                j += 2
                continue
            if c == quote or c == "\n":
                j += 1
                break
            j += 1
        self.emit(text[self.i:j])
        self.i = j

    def long_bracket(self, emit):
        """At a long bracket's '[': consume through its closing bracket; return the text."""
        text = self.text
        level = long_bracket_level(text, self.i)
        close = "]" + "=" * level + "]"
        end = text.find(close, self.i + level + 2)
        end = len(text) if end < 0 else end + len(close)
        body = text[self.i:end]
        self.i = end
        if emit:
            self.emit(body)
        return body

    def backtick_string(self):
        text = self.text
        self.emit("`")
        self.i += 1
        start = self.i
        while self.i < len(text):
            c = text[self.i]
            if c == "\\":
                self.i += 2
                continue
            if c == "`":
                self.i += 1
                self.emit(text[start:self.i])
                return
            if c == "{":
                self.i += 1
                self.emit(text[start:self.i])
                self.code("}")
                if self.i < len(text):  # the closing brace
                    self.emit("}")
                    self.i += 1
                start = self.i
                continue
            if c == "\n":
                break
            self.i += 1
        self.emit(text[start:self.i])


def finish(stripped, original, comment_lines, compact):
    """Trim what a removed comment left at a line's end; with compact, drop the lines it emptied."""
    out_lines = stripped.split("\n")
    orig_lines = original.split("\n")
    kept = []
    for n, line in enumerate(out_lines):
        if n in comment_lines:
            cr = line.endswith("\r")
            body = line[:-1] if cr else line
            body = body.rstrip(" \t")
            if compact and body == "" and n < len(orig_lines) and orig_lines[n].strip() != "":
                continue
            line = body + ("\r" if cr else "")
        kept.append(line)
    return "\n".join(kept)


def output_path(path):
    return path.with_name(path.stem + "_nocomments" + path.suffix)


def main(argv):
    parser = argparse.ArgumentParser(description="Remove every comment from Lua / Luau files.")
    parser.add_argument("files", nargs="+", type=Path)
    parser.add_argument("--compact", action="store_true", help="also drop lines that held only comments")
    parser.add_argument("--strip-directives", action="store_true", help="also remove --! directives")
    parser.add_argument("-o", "--output", type=Path, help="output file (one input only)")
    args = parser.parse_args(argv)
    if args.output and len(args.files) != 1:
        parser.error("-o takes one input file")
    for path in args.files:
        text = path.read_bytes().decode("latin-1")
        stripper = Stripper(text, args.strip_directives)
        stripped = stripper.run()
        result = finish(stripped, text, stripper.comment_lines, args.compact)
        out = args.output or output_path(path)
        out.write_bytes(result.encode("latin-1"))
        print(f"{path} -> {out}: {stripper.removed} comment(s) removed")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
