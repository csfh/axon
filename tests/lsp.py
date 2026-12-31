#!/usr/bin/env python3
"""`xo lsp` in whole sessions: this script is the editor."""

import json
import os
import re
import select
import stat
import subprocess
import sys
import tempfile
import time
import urllib.parse

BIN = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "./build/debug/xo")
passed = 0
failures = 0


def check(name, got, want):
    global passed, failures
    if got == want:
        print(f"  ok   {name}")
        passed += 1
    else:
        print(f"FAIL {name}:\n  got  {got!r}\n  want {want!r}", file=sys.stderr)
        failures += 1


def uri_of(path):
    return "file://" + urllib.parse.quote(path)


class Editor:
    """Starts `xo lsp` for the folder `root`, and keeps what it says about errors."""

    def __init__(self, root=None, utf8=True, watch=False, start=True):
        self.process = subprocess.Popen([BIN, "lsp"], stdin=subprocess.PIPE,
                                        stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.input = b""
        self.last_id = 0
        self.errors = {}
        self.requests = []
        self.texts = {}
        if start:
            self.info = self.ask("initialize", {
                "rootUri": uri_of(root) if root else None,
                "capabilities": {
                    "general": {"positionEncodings": ["utf-8"] if utf8 else ["utf-16"]},
                    "textDocument": {"hover": {"contentFormat": ["markdown", "plaintext"]}},
                    "workspace": {"didChangeWatchedFiles": {"dynamicRegistration": watch}},
                },
            })["result"]
            self.tell("initialized", {})

    def send(self, message):
        body = message if isinstance(message, bytes) else json.dumps(message).encode()
        self.process.stdin.write(b"Content-Length: %d\r\n\r\n" % len(body) + body)
        self.process.stdin.flush()

    def tell(self, method, params):
        self.send({"jsonrpc": "2.0", "method": method, "params": params})

    def receive(self, seconds=30):
        """The next message, or None if there is none in this time."""
        end = time.time() + seconds
        while True:
            header, found, rest = self.input.partition(b"\r\n\r\n")
            if found:
                length = int(header.split(b":")[1])
                if len(rest) >= length:
                    self.input = rest[length:]
                    message = json.loads(rest[:length])
                    if message.get("method") == "textDocument/publishDiagnostics":
                        params = message["params"]
                        self.errors[params["uri"]] = params["diagnostics"]
                    elif "method" in message:
                        self.requests.append(message)
                    return message
            wait = end - time.time()
            if wait <= 0 or not select.select([self.process.stdout], [], [], wait)[0]:
                return None
            data = os.read(self.process.stdout.fileno(), 1 << 16)
            if not data:
                raise EOFError(self.process.stderr.read().decode(errors="replace")[-3000:])
            self.input += data

    def ask(self, method, params):
        self.last_id += 1
        self.send({"jsonrpc": "2.0", "id": self.last_id, "method": method, "params": params})
        while True:
            message = self.receive()
            if message is None:
                raise TimeoutError(method)
            if message.get("id") == self.last_id and "method" not in message:
                return message

    def open(self, path, text=None):
        if text is None:
            with open(path, encoding="utf-8", newline="") as file:
                text = file.read()
        self.texts[path] = text
        self.tell("textDocument/didOpen", {"textDocument": {
            "uri": uri_of(path), "languageId": "axon", "version": 1, "text": text}})

    def change(self, path, text):
        self.texts[path] = text
        self.tell("textDocument/didChange", {
            "textDocument": {"uri": uri_of(path), "version": 2},
            "contentChanges": [{"text": text}]})

    def close(self, path):
        self.tell("textDocument/didClose", {"textDocument": {"uri": uri_of(path)}})

    def about(self, what, path, mark):
        """Asks about the place in the open file where `mark` is, at the `@` in it."""
        text = self.texts[path]
        assert text.count(mark.replace("@", "")) == 1, mark
        at = text.index(mark.replace("@", "")) + mark.index("@")
        line = text.count("\n", 0, at)
        column = len(text[text.rfind("\n", 0, at) + 1:at].encode())
        return self.ask("textDocument/" + what, {
            "textDocument": {"uri": uri_of(path)},
            "position": {"line": line, "character": column}})["result"]

    def hover(self, path, mark):
        """What is said about a place, without the marks of Markdown around the code."""
        result = self.about("hover", path, mark)
        return result and re.sub(r"```(axon)?\n", "", result["contents"]["value"]).strip()

    def definition(self, path, mark):
        """The place where a name is made: file, line and column, from 1."""
        result = self.about("definition", path, mark)
        if result is None:
            return None
        start = result["range"]["start"]
        name = os.path.basename(urllib.parse.unquote(result["uri"]))
        return f"{name}:{start['line'] + 1}:{start['character'] + 1}"

    def shown(self):
        """All errors that the editor shows now, once all changes are checked."""
        for path in self.texts:
            self.ask("textDocument/hover", {"textDocument": {"uri": uri_of(path)},
                                            "position": {"line": 0, "character": 0}})
            break
        lines = []
        for uri, errors in self.errors.items():
            for error in errors:
                start, end = error["range"]["start"], error["range"]["end"]
                lines.append(f"{os.path.basename(uri)}:{start['line'] + 1}:"
                             f"{start['character'] + 1}-{end['character'] + 1}: "
                             f"{error['message']}")
        return sorted(lines)

    def end(self):
        self.ask("shutdown", None)
        self.tell("exit", None)
        status = self.process.wait(30)
        said = self.process.stderr.read().decode(errors="replace")
        check("ends well", (status, said), (0, ""))


def write(root, name, text):
    path = os.path.join(root, name)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="") as file:
        file.write(text)
    return path


def apply(text, edits):
    data = text.encode()
    starts = [0] + [m.end() for m in re.finditer(rb"\r\n|\r|\n", data)]
    for edit in reversed(edits):
        start, end = (starts[p["line"]] + p["character"]
                      for p in (edit["range"]["start"], edit["range"]["end"]))
        data = data[:start] + edit["newText"].encode() + data[end:]
    return data.decode()


NAMES = """/ std/io
/ std/str

# LIMIT = 10
; Adds two numbers.
; They have one type.
$ add = (a, b) {
  $ sum = a + b
  ^ sum
}

% point {
  $ x = 0
  ~ y = 0
}
@ point {
  $ far = (n) {
    ^ .x > n
  }
}

~ p = point{ x: 1, y: 2 }
~ p.y = 3
~ total = 0
$ count = (n) {
  ~ total = total + n
}
count(LIMIT)
$ names = ['a', 'b']
$ sizes = str.len(names[0])
io.print("{add(1, 2)} of {p.far(1)} {total} {names.len} {sizes}")
io.print(add(1.5, 2.5))
"""


def test_names(root):
    path = write(root, "names/names.axon", NAMES)
    e = Editor(os.path.dirname(path))
    e.open(path)
    check("no errors", e.shown(), [])
    for name, mark, said in [
        ("function", "$ @add = (", "add(a: i64, b: i64) -> i64\nadd(a: f64, b: f64) -> f64\n\n"
                                   "Adds two numbers.\nThey have one type."),
        ("call", "{@add(1, 2)}", "add(a: i64, b: i64) -> i64\n\n"
                                 "Adds two numbers.\nThey have one type."),
        ("parameter", "= @a + b", "a: i64 or f64"),
        ("variable in a function", "$ @sum = a", "$ sum: i64 or f64"),
        ("behind a name", "^ sum@\n", "$ sum: i64 or f64"),
        ("constant", "count(@LIMIT)", "# LIMIT: i64 = 10"),
        ("shape", "p = @point{", "% point {\n  $ x: i64\n  ~ y: i64\n  far(n)\n}"),
        ("field in a literal", "point{ @x: 1", "$ point.x: i64"),
        ("field that changes", "~ p.@y = 3", "~ point.y: i64"),
        ("field in a method", "^ .@x > n", "$ point.x: i64"),
        ("method in a text", "{p.@far(1)}", "point.far(n: i64) -> bool"),
        ("outside name in a function", "~ @total = total + n", "~ total: i64"),
        ("list", "len(@names[0])", "$ names: [str]"),
        ("length", "{names.@len}", "len: i64"),
        ("number", "~ total = @0", None),
        ("comment", "; Adds @two", None),
    ]:
        check(f"says {name}", e.hover(path, mark), said)
    check("says module function", e.hover(path, "str.@len(").split("\n")[0], "len(s: str) -> i64")
    check("says module", e.hover(path, "@str.len(").split("\n")[0], "/ std/str")
    for name, mark, place in [
        ("function", "io.print(@add(1.5", "names.axon:7:3"),
        ("function in a text", "{@add(1, 2)}", "names.axon:7:3"),
        ("parameter", "a + @b", "names.axon:7:13"),
        ("outside name", "= @total + n", "names.axon:24:3"),
        ("shape", "~ p = @point", "names.axon:12:3"),
        ("field", "~ p.@y = 3", "names.axon:14:5"),
        ("method", "{p.@far(1)}", "names.axon:17:5"),
        ("module", "@str.len(", "str.axon:1:1"),
        ("nothing", "point@{ x: 1, ", "names.axon:12:3"),
        ("length", "{names.@len}", None),
    ]:
        check(f"goes to {name}", e.definition(path, mark), place)

    found = e.about("definition", path, "str.@len(")
    source = urllib.parse.unquote(found["uri"])[len("file://"):]
    check("std has a file", source.endswith("/std/str.axon") and os.path.exists(source), True)
    check("std file is read-only", stat.S_IMODE(os.stat(source).st_mode), 0o444)
    line = open(source, encoding="utf-8").read().split("\n")[found["range"]["start"]["line"]]
    check("std place", line, "$ len = (s) {")
    e.open(source)
    check("std has no errors", e.shown(), [])
    e.end()


def test_errors(root):
    path = write(root, "errors/a b%.axon", "/ std/io\n\nio.print(1)\n")
    e = Editor(os.path.dirname(path))
    e.open(path)
    check("starts without errors", e.shown(), [])
    e.change(path, "/ std/io\n\nio.print(nme)\n")
    message = e.receive()
    check("errors come by themselves", message["method"], "textDocument/publishDiagnostics")
    check("and have the version", message["params"]["version"], 2)
    check("unknown name", e.shown(), ["a%20b%25.axon:3:10-13: undefined name 'nme'"])
    e.change(path, "/ std/io\n\nio.print(1\n")
    check("syntax error", len(e.shown()) > 0, True)
    e.change(path, "/ std/io\n$ f = (a) {\n  ^ a + 1\n}\n$ g = f(1)\n$ h = (\nio.print(g)\n")
    check("says types next to a syntax error", e.hover(path, "$ @g = f"), "$ g: i64")
    e.change(path, "/ std/io\n/ std/str\nio.print('{'\n)\nstr.len(5)\n")
    e.change(path, "/ std/io\n/ std/str\n$ n = str.len(5)\nio.print(n)\n")
    check("an error in std is at the call",
          [x for x in e.shown()], ["a%20b%25.axon:3:7-10: expected str or bytes, got i64"])
    note = e.errors[uri_of(path)][0]["relatedInformation"][0]
    check("and says where in std", note["location"]["uri"].endswith("/std/str.axon"), True)
    e.change(path, "/ std/io\n/ std/str\nio.print(1)\n")
    check("unused", e.shown(), ["a%20b%25.axon:2:1-10: module 'str' is never used"])
    check("unused is gray", e.errors[uri_of(path)][0].get("tags"), [1])
    e.change(path, "/ std/io\n$ xs = [1]\n+ t = {\n  ~ xs[] = 2\n}\n- t\nio.print(xs)\n")
    check("an error about tasks", [x.split(": ")[0] for x in e.shown()],
          ["a%20b%25.axon:4:5-7"])
    e.change(path, "/ std/io\nio.print(\"{nme} and {1 + }\")\n")
    check("errors in a text", len(e.shown()), 2)
    e.close(path)
    e.texts.clear()
    e.open(write(root, "errors/ok.axon", "$ _ = 1\n"))
    check("a closed file has none", e.shown(), [])
    e.end()


def test_projects(root):
    folder = os.path.join(root, "project")
    main = write(root, "project/main.axon",
                 "/ std/io\n/ ./lib/shop\n/ ./parts\n\n"
                 "$ s = shop.cart{ items: ['a'] }\nio.print(shop.size(s))\nio.print(parts.both(2))\n")
    shop = write(root, "project/lib/shop.axon",
                 "\\ cart, size\n\n% cart {\n  $ items\n}\n$ size = (c) {\n  ^ c.items.len\n}\n")
    one = write(root, "project/parts/one.axon", "\\ both\n\n$ both = (n) {\n  ^ n + more\n}\n")
    write(root, "project/parts/a_two.axon", "$ more = 1\n")
    e = Editor(folder, watch=True)
    e.open(shop)
    check("a module is checked with its program", e.shown(), [])
    check("so its types are known", e.hover(shop, "$ @size"), "size(c: cart) -> i64")
    check("also of fields", e.hover(shop, "  $ @items"), "$ cart.items: [str]")
    check("asks to watch files", [r["method"] for r in e.requests], ["client/registerCapability"])
    e.open(one)
    e.change(shop, e.texts[shop].replace("$ size", "$ count").replace("cart, size", "cart, count"))
    check("an unsaved change shows in others", e.shown(),
          ["main.axon:6:15-19: module 'shop' does not export 'size'"])
    e.open(main)
    e.change(main, e.texts[main].replace("shop.size", "shop.count"))
    e.change(one, e.texts[one].replace("n + more", "n + mor"))
    check("a file of a folder module", e.shown(), ["one.axon:4:9-12: undefined name 'mor'"])
    e.change(one, e.texts[one].replace("mor", "more"))
    e.change(main, e.texts[main] + "\\ x\n/ ./new\n$ _ = new.f(1)\n".replace("\\ x\n", ""))
    check("a missing file", e.shown(), ["main.axon:8:1-8: cannot find module './new'"])
    new = write(root, "project/new.axon", "\\ f\n$ f = (a) {\n  ^ a\n}\n")
    e.tell("workspace/didChangeWatchedFiles", {"changes": [{"uri": uri_of(new), "type": 1}]})
    check("is there after all", e.shown(), [])
    check("goes to another file", e.definition(main, "new.@f(1)"), "new.axon:2:3")
    check("goes to an import", e.definition(main, "/ ./@new\n"), "new.axon:1:1")
    e.end()

    e = Editor(folder)
    lone = write(root, "alone/lib.axon", "\\ job\n% job {\n  $ size\n}\n")
    e.open(lone)
    check("a module that nobody uses", e.shown(), [])
    e.end()


def test_format(root):
    path = write(root, "format.axon", "")
    text = ("$  x=1\r\n\r\n\r\n\r\n$ e = 'ü'  ; ö\n\n\n\n~ y=[ x,x ]\n? x==1{\n~ y[]=2\n}\n"
            "$ _ = (y,e)\n\n\n")
    e = Editor(root)
    e.open(path, text)
    asked = {"textDocument": {"uri": uri_of(path)}, "options": {}}
    edits = e.ask("textDocument/formatting", asked)["result"]
    file = write(root, "by_command.axon", text)
    subprocess.run([BIN, "fmt", file], check=True, stdout=subprocess.DEVNULL)
    with open(file, encoding="utf-8", newline="") as want:
        done = want.read()
    check("lays out as xo fmt", apply(text, edits), done)
    check("with small edits", max(len(edit["newText"]) for edit in edits) < 14, True)
    e.change(path, done)
    check("and has nothing to do then", e.ask("textDocument/formatting", asked)["result"], [])
    e.change(path, "$ x = (\n")
    check("leaves syntax errors", e.ask("textDocument/formatting", asked)["result"], None)
    e.end()


def test_utf16(root):
    path = write(root, "wide.axon", "$ a = 1\n$ b = ('é😀', a, nme)\n$ _ = b\n")
    e = Editor(root, utf8=False)
    check("counts as the editor does", e.info["capabilities"]["positionEncoding"], "utf-16")
    e.open(path)
    result = e.ask("textDocument/hover", {"textDocument": {"uri": uri_of(path)},
                                          "position": {"line": 1, "character": 14}})["result"]
    check("finds a name behind wide characters", result["range"],
          {"start": {"line": 1, "character": 14}, "end": {"line": 1, "character": 15}})
    check("and shows errors there", [x.split(": ")[0] for x in e.shown()], ["wide.axon:2:18-21"])
    e.end()


def test_c(root):
    if "PKG_CONFIG_PATH" not in os.environ:
        return
    path = write(root, "c.axon", "/ c/things\n/ std/io\nio.print(things.add(1, 2))\n")
    e = Editor(root)
    e.open(path)
    check("C has no errors", e.shown(), [])
    check("says C function", e.hover(path, "things.@add("), "things_add(i32, i32) -> i32")
    e.change(path, e.texts[path].replace("1, 2))", "1, 2"))
    check("also next to a syntax error", e.hover(path, "things.@add("),
          "things_add(i32, i32) -> i32")
    e.end()


def test_protocol(root):
    e = Editor(start=False)
    check("first comes initialize", e.ask("shutdown", None)["error"]["code"], -32002)
    e.ask("initialize", {"capabilities": {}})
    check("unknown requests", e.ask("textDocument/unknown", {})["error"]["code"], -32601)
    e.tell("$/unknown", {})
    e.send(b"{ not json")
    check("broken JSON", e.receive()["error"]["code"], -32700)
    e.send(b"[" * 1000)
    check("deep JSON", e.receive()["error"]["code"], -32700)
    check("unknown file", e.ask("textDocument/hover", {
        "textDocument": {"uri": "file:///none"}, "position": {}})["result"], None)
    e.tell("textDocument/didOpen", {"textDocument": {
        "uri": "untitled:Untitled-1", "version": 1, "text": "$ a = 1\n$ b = nme\n"}})
    check("a file without a path", e.receive()["params"]["uri"], "untitled:Untitled-1")
    e.end()

    e = Editor()
    e.process.stdin.close()
    check("the editor goes away", e.process.wait(30), 1)
    ran = subprocess.run([BIN, "lsp"], input=b"hello\r\n\r\n", capture_output=True)
    check("not an editor", (ran.returncode, ran.stdout, b"for editors" in ran.stderr),
          (1, b"", True))
    ran = subprocess.run([BIN, "lsp", "--port"], capture_output=True)
    check("unknown option", (ran.returncode, ran.stdout), (2, b""))


with tempfile.TemporaryDirectory() as folder:
    os.environ["AXON_CACHE_DIR"] = os.path.join(folder, "cache")
    folder = os.path.realpath(folder)
    for test in (test_names, test_errors, test_projects, test_format, test_utf16, test_c,
                 test_protocol):
        test(os.path.join(folder, "work"))
if failures > 0:
    print(f"{failures} of {passed + failures} lsp tests failed", file=sys.stderr)
    sys.exit(1)
print(f"{passed} lsp tests passed")
