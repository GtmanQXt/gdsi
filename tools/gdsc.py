#!/usr/bin/env python3
"""GDSi script compiler: a subset of GDScript 2 to a compact bytecode that source/gdsi/gds_vm.c runs.

Supported (see README for the full list): var/const/enum/signal, @export/@onready, func with default
arguments, if/elif/else, while, for (range, arrays, strings, ints), match on values, break/continue/
pass/return, the usual operators (and/or/not, ternary `a if c else b`, `in`, bit operators, `**`),
arrays, Vector2/Vector3, $Node paths, signals (emit/connect, and connections made in the editor),
Input actions, and a set of built-in functions and node properties.

Not supported (a clear error points at the line): await, dictionaries, lambdas, inner classes,
static functions, setters/getters, `is` checks, super, preload/load.

Numbers: int is 32-bit; float is fixed point 20.12 (about +-524288, steps of 1/4096) like the rest
of the engine.

    python3 tools/gdsc.py --ops-header > source/gdsi/gds_ops.h
    python3 tools/gdsc.py --check script.gd
"""
import struct
import sys

# ------------------------------------------------------------------ opcodes (gds_ops.h is made from this)
# operands: b = u8, h = u16, i = i32, w = u32 (jump target, offset in the code blob)
OPS = [
    ("NOP", ""), ("PUSH_NIL", ""), ("PUSH_TRUE", ""), ("PUSH_FALSE", ""),
    ("PUSH_INT", "i"), ("PUSH_FLOAT", "i"), ("PUSH_CONST", "h"), ("PUSH_SELF", ""),
    ("PUSH_SINGLETON", "b"), ("PUSH_CALLABLE", "h"), ("PUSH_SIGNAL", "h"),
    ("LOAD_LOCAL", "b"), ("STORE_LOCAL", "b"), ("LOAD_MEMBER", "b"), ("STORE_MEMBER", "b"),
    ("GET_PROP", "h"), ("SET_PROP", "h"), ("GET_INDEX", ""), ("SET_INDEX", ""), ("GET_NODE", "h"),
    ("POP", ""), ("DUP", ""), ("DUP2", ""),
    ("ADD", ""), ("SUB", ""), ("MUL", ""), ("DIV", ""), ("MOD", ""), ("POW", ""), ("NEG", ""),
    ("NOT", ""), ("BNOT", ""), ("BAND", ""), ("BOR", ""), ("BXOR", ""), ("SHL", ""), ("SHR", ""),
    ("EQ", ""), ("NE", ""), ("LT", ""), ("LE", ""), ("GT", ""), ("GE", ""), ("IN", ""),
    ("TO_INT", ""), ("TO_FLOAT", ""),
    ("JMP", "w"), ("JMP_IF_FALSE", "w"), ("JMP_IF_TRUE", "w"), ("JMP_IF_ARGC_GT", "bw"),
    ("CALL_FUNC", "hb"), ("CALL_METHOD", "hb"), ("CALL_BUILTIN", "hb"),
    ("RETURN", ""), ("RETURN_NIL", ""), ("MAKE_ARRAY", "h"),
    ("ITER_NEXT", "bbbw"), ("FOR_RANGE", "bbbbw"),
]
OP = {name: i for i, (name, _) in enumerate(OPS)}
OPERANDS = {name: fmt for name, fmt in OPS}

SINGLETONS = {"Input": 0}

# value types of constants (match GDS_* in gds_vm.h)
T_NIL, T_BOOL, T_INT, T_FLOAT, T_STRING, T_VEC2, T_VEC3 = range(7)

BUILTIN_FUNCS = {
    "print", "printerr", "push_error", "push_warning", "str", "int", "float", "bool", "len", "abs", "sign",
    "min", "max", "clamp", "lerp", "sin", "cos", "tan", "atan2", "sqrt", "pow", "floor", "ceil", "round",
    "randi", "randf", "randi_range", "randf_range", "randomize", "deg_to_rad", "rad_to_deg", "move_toward",
    "posmod", "fmod", "absf", "absi", "minf", "maxf", "mini", "maxi", "clampf", "clampi", "floorf", "ceilf",
    "roundf", "Vector2", "Vector3", "Vector2i", "Vector3i",
}
# names a script may use bare, meaning self.<name> (properties) or self.<name>(...) (methods)
NODE_PROPS = {"position", "rotation", "rotation_degrees", "scale", "visible", "text", "name"}
NODE_METHODS = {
    "get_node", "get_parent", "play", "stop", "is_playing", "rotate_x", "rotate_y", "rotate_z", "translate",
    "hide", "show", "queue_free", "emit_signal", "has_node", "get_child", "get_child_count", "get_tree",
    "set_process", "is_visible", "get_children",
}
VEC_CONSTS = {
    "Vector3": {"ZERO": (0, 0, 0), "ONE": (1, 1, 1), "UP": (0, 1, 0), "DOWN": (0, -1, 0), "LEFT": (-1, 0, 0),
                "RIGHT": (1, 0, 0), "FORWARD": (0, 0, -1), "BACK": (0, 0, 1)},
    "Vector2": {"ZERO": (0, 0), "ONE": (1, 1), "UP": (0, -1), "DOWN": (0, 1), "LEFT": (-1, 0), "RIGHT": (1, 0)},
}
VEC_CONSTS["Vector3i"] = VEC_CONSTS["Vector3"]
VEC_CONSTS["Vector2i"] = VEC_CONSTS["Vector2"]
GLOBAL_CONSTS = {"PI": 3.141592653589793, "TAU": 6.283185307179586}

KEYWORDS = {
    "if", "elif", "else", "for", "while", "in", "break", "continue", "pass", "return", "var", "const", "func",
    "extends", "class_name", "signal", "enum", "match", "and", "or", "not", "true", "false", "null", "self",
    "static", "await", "yield", "class", "super", "is", "as", "breakpoint", "assert", "preload",
}
UNSUPPORTED = {
    "await": "await no está soportado (no hay corrutinas)",
    "yield": "yield no está soportado",
    "class": "las clases internas no están soportadas",
    "static": "las funciones estáticas no están soportadas",
    "super": "super no está soportado",
    "is": "`is` no está soportado",
    "preload": "preload no está soportado: pon la escena o el recurso en el árbol de la escena",
}
FX = 4096


class CompileError(Exception):
    def __init__(self, path, line, msg):
        super().__init__("%s:%d: %s" % (path, line, msg))


# ------------------------------------------------------------------ lexer
class Tok:
    __slots__ = ("kind", "val", "line")

    def __init__(self, kind, val, line):
        self.kind, self.val, self.line = kind, val, line

    def __repr__(self):
        return "%s:%r@%d" % (self.kind, self.val, self.line)


OPERATORS = sorted("""** **= <<= >>= == != <= >= += -= *= /= %= &= |= ^= << >> && || -> := + - * / % < > = & | ^ ~ ! ( ) [ ] { } , . : ;""".split(),
                   key=len, reverse=True)


def lex(src, path):
    toks = []
    indents = [0]
    depth = 0
    lines = src.replace("\r\n", "\n").replace("\r", "\n").split("\n")
    i = 0
    cont = False                       # the previous line ended in a backslash
    while i < len(lines):
        line = lines[i]
        ln = i + 1
        i += 1
        pos = 0
        if depth == 0 and not cont:
            # indentation
            col = 0
            while pos < len(line) and line[pos] in " \t":
                col += 4 - col % 4 if line[pos] == "\t" else 1
                pos += 1
            rest = line[pos:]
            if not rest.strip() or rest.lstrip().startswith("#"):
                continue
            if col > indents[-1]:
                indents.append(col)
                toks.append(Tok("indent", None, ln))
            while col < indents[-1]:
                indents.pop()
                toks.append(Tok("dedent", None, ln))
            if col != indents[-1]:
                raise CompileError(path, ln, "sangría inconsistente")
        cont = False
        while pos < len(line):
            c = line[pos]
            if c in " \t":
                pos += 1
                continue
            if c == "#":
                break
            if c == "\\" and line[pos:].strip() == "\\":
                cont = True
                break
            if c.isalpha() or c == "_":
                j = pos
                while j < len(line) and (line[j].isalnum() or line[j] == "_"):
                    j += 1
                w = line[pos:j]
                toks.append(Tok("kw" if w in KEYWORDS else "id", w, ln))
                pos = j
                continue
            if c.isdigit() or (c == "." and pos + 1 < len(line) and line[pos + 1].isdigit()):
                j = pos
                if line.startswith(("0x", "0X"), pos):
                    j += 2
                    while j < len(line) and (line[j] in "0123456789abcdefABCDEF_"):
                        j += 1
                    toks.append(Tok("int", int(line[pos + 2:j].replace("_", ""), 16), ln))
                elif line.startswith(("0b", "0B"), pos):
                    j += 2
                    while j < len(line) and line[j] in "01_":
                        j += 1
                    toks.append(Tok("int", int(line[pos + 2:j].replace("_", ""), 2), ln))
                else:
                    isf = False
                    while j < len(line) and (line[j].isdigit() or line[j] == "_"):
                        j += 1
                    if j < len(line) and line[j] == "." and not (j + 1 < len(line) and line[j + 1].isalpha()):
                        isf = True
                        j += 1
                        while j < len(line) and (line[j].isdigit() or line[j] == "_"):
                            j += 1
                    if j < len(line) and line[j] in "eE":
                        k = j + 1
                        if k < len(line) and line[k] in "+-":
                            k += 1
                        if k < len(line) and line[k].isdigit():
                            isf = True
                            j = k
                            while j < len(line) and line[j].isdigit():
                                j += 1
                    text = line[pos:j].replace("_", "")
                    toks.append(Tok("float", float(text), ln) if isf else Tok("int", int(text), ln))
                pos = j
                continue
            if c in "\"'" or (c in "&^" and pos + 1 < len(line) and line[pos + 1] in "\"'"):
                if c in "&^":                       # StringName / NodePath literals: plain strings here
                    pos += 1
                    c = line[pos]
                triple = line.startswith(c * 3, pos)
                q = c * 3 if triple else c
                pos += len(q)
                out = []
                while True:
                    if pos >= len(line):
                        if not triple or i >= len(lines):
                            raise CompileError(path, ln, "cadena sin cerrar")
                        out.append("\n")
                        line = lines[i]
                        i += 1
                        pos = 0
                        continue
                    if line.startswith(q, pos):
                        pos += len(q)
                        break
                    ch = line[pos]
                    if ch == "\\" and pos + 1 < len(line):
                        e = line[pos + 1]
                        out.append({"n": "\n", "t": "\t", "\\": "\\", '"': '"', "'": "'", "r": "\r", "0": "\0"}.get(e, e))
                        pos += 2
                        continue
                    out.append(ch)
                    pos += 1
                toks.append(Tok("str", "".join(out), ln))
                continue
            if c == "$" or c == "%":
                if c == "%" and not (pos + 1 < len(line) and (line[pos + 1].isalpha() or line[pos + 1] == "_")):
                    pass                            # the modulo operator
                elif c == "%" and toks and toks[-1].kind in ("id", "int", "float", "str") or \
                        c == "%" and toks and toks[-1].val in (")", "]"):
                    pass
                else:
                    if c == "%":
                        raise CompileError(path, ln, "los nodos únicos (%Nombre) no están soportados: usa $Ruta")
                    pos += 1
                    if pos < len(line) and line[pos] in "\"'":
                        q = line[pos]
                        j = line.index(q, pos + 1)
                        toks.append(Tok("node", line[pos + 1:j], ln))
                        pos = j + 1
                    else:
                        # segments are names or "..", separated by "/"; a "." after a name is member access
                        j = pos
                        while True:
                            if line.startswith("..", j):
                                j += 2
                            else:
                                k = j
                                while j < len(line) and (line[j].isalnum() or line[j] == "_"):
                                    j += 1
                                if j == k:
                                    raise CompileError(path, ln, "ruta de nodo vacía después de $")
                            if j < len(line) and line[j] == "/":
                                j += 1
                                continue
                            break
                        toks.append(Tok("node", line[pos:j], ln))
                        pos = j
                    continue
            if c == "@":
                j = pos + 1
                while j < len(line) and (line[j].isalnum() or line[j] == "_"):
                    j += 1
                toks.append(Tok("annot", line[pos + 1:j], ln))
                pos = j
                continue
            for op in OPERATORS:
                if line.startswith(op, pos):
                    if op in "([{":
                        depth += 1
                    elif op in ")]}":
                        depth = max(0, depth - 1)
                    toks.append(Tok("op", op, ln))
                    pos += len(op)
                    break
            else:
                raise CompileError(path, ln, "carácter inesperado %r" % c)
        if depth == 0 and not cont:
            if toks and toks[-1].kind not in ("nl", "indent", "dedent"):
                toks.append(Tok("nl", None, ln))
    toks.append(Tok("nl", None, len(lines)))
    while len(indents) > 1:
        indents.pop()
        toks.append(Tok("dedent", None, len(lines)))
    toks.append(Tok("eof", None, len(lines)))
    return toks


# ------------------------------------------------------------------ parser (to a tuple AST)
class Parser:
    def __init__(self, toks, path):
        self.t = toks
        self.p = 0
        self.path = path

    def err(self, msg, line=None):
        raise CompileError(self.path, line if line is not None else self.peek().line, msg)

    def peek(self, k=0):
        return self.t[min(self.p + k, len(self.t) - 1)]

    def next(self):
        tok = self.t[self.p]
        self.p += 1
        return tok

    def at(self, kind, val=None):
        tok = self.peek()
        return tok.kind == kind and (val is None or tok.val == val)

    def accept(self, kind, val=None):
        if self.at(kind, val):
            return self.next()
        return None

    def expect(self, kind, val=None, what=None):
        if not self.at(kind, val):
            tok = self.peek()
            got = {"nl": "fin de línea", "indent": "sangría", "dedent": "fin de bloque", "eof": "fin del archivo"}.get(
                tok.kind, repr(tok.val))
            self.err("se esperaba %s y hay %s" % (what or repr(val or kind), got))
        return self.next()

    def check_unsupported(self):
        tok = self.peek()
        if tok.kind == "kw" and tok.val in UNSUPPORTED:
            self.err(UNSUPPORTED[tok.val])

    # ---- class level
    def parse_class(self):
        cls = {"extends": None, "members": [], "consts": [], "funcs": [], "signals": [], "enums": []}
        annots = []
        while not self.at("eof"):
            if self.accept("nl") or self.accept(";"):
                continue
            tok = self.peek()
            if tok.kind == "annot":
                self.next()
                name = tok.val
                if self.accept("op", "("):          # @export_range(0, 10) and friends: arguments ignored
                    d = 1
                    while d:
                        t2 = self.next()
                        if t2.kind == "op" and t2.val in "([{":
                            d += 1
                        elif t2.kind == "op" and t2.val in ")]}":
                            d -= 1
                annots.append(name)
                self.accept("nl")
                continue
            self.check_unsupported()
            if tok.kind == "kw" and tok.val == "extends":
                self.next()
                t2 = self.next()
                cls["extends"] = t2.val
                while self.accept("op", "."):
                    self.next()
                self.expect("nl")
            elif tok.kind == "kw" and tok.val == "class_name":
                self.next()
                self.expect("id")
                if self.accept("kw", "extends"):
                    cls["extends"] = self.next().val
                self.expect("nl")
            elif tok.kind == "kw" and tok.val == "var":
                m = self.parse_var()
                m["export"] = any(a.startswith("export") for a in annots)
                m["onready"] = "onready" in annots
                cls["members"].append(m)
                annots = []
            elif tok.kind == "kw" and tok.val == "const":
                cls["consts"].append(self.parse_var(const=True))
            elif tok.kind == "kw" and tok.val == "signal":
                self.next()
                cls["signals"].append(self.expect("id").val)
                if self.accept("op", "("):
                    while not self.accept("op", ")"):
                        self.next()
                self.expect("nl")
            elif tok.kind == "kw" and tok.val == "enum":
                self.next()
                name = self.accept("id")
                self.expect("op", "{")
                vals, nxt = {}, 0
                while not self.accept("op", "}"):
                    self.accept("nl")
                    if self.accept("op", "}"):
                        break
                    k = self.expect("id").val
                    if self.accept("op", "="):
                        neg = bool(self.accept("op", "-"))
                        nxt = self.expect("int").val * (-1 if neg else 1)
                    vals[k] = nxt
                    nxt += 1
                    self.accept("op", ",")
                cls["enums"].append((name.val if name else None, vals))
                self.accept("nl")
            elif tok.kind == "kw" and tok.val == "func":
                cls["funcs"].append(self.parse_func())
                annots = []
            else:
                self.err("no se esperaba %r aquí (fuera de una función)" % tok.val)
        return cls

    def parse_type(self):
        t = self.expect("id").val if not self.at("kw", "null") else self.next().val
        if self.accept("op", "["):                  # Array[int]
            self.parse_type()
            self.expect("op", "]")
        return t

    def parse_var(self, const=False):
        line = self.next().line
        name = self.expect("id").val
        typ, init = None, None
        if self.accept("op", ":="):
            init = self.parse_expr()
            typ = {"int": "int", "float": "float"}.get(init[0])
        else:
            if self.accept("op", ":"):
                if self.at("nl"):
                    self.err("los setters y getters (var x: get/set) no están soportados")
                typ = self.parse_type()
            if self.accept("op", "="):
                init = self.parse_expr()
        if self.at("op", ":"):
            self.err("los setters y getters no están soportados")
        self.expect("nl", what="fin de línea")
        return {"name": name, "type": typ, "init": init, "line": line, "const": const}

    def parse_func(self):
        line = self.next().line
        name = self.expect("id").val
        self.expect("op", "(")
        params = []
        while not self.accept("op", ")"):
            pname = self.expect("id").val
            ptype, default = None, None
            if self.accept("op", ":="):
                default = self.parse_expr()
            else:
                if self.accept("op", ":"):
                    ptype = self.parse_type()
                if self.accept("op", "="):
                    default = self.parse_expr()
            params.append((pname, ptype, default))
            if not self.accept("op", ","):
                self.expect("op", ")")
                break
        if self.accept("op", "->"):
            self.parse_type()
        self.expect("op", ":")
        body = self.parse_block()
        return {"name": name, "params": params, "body": body, "line": line}

    def parse_block(self):
        if not self.at("nl"):                       # func f(): return 1
            stmts = [self.parse_simple()]
            while self.accept("op", ";"):
                if self.at("nl"):
                    break
                stmts.append(self.parse_simple())
            self.expect("nl")
            return stmts
        self.expect("nl")
        self.expect("indent", what="un bloque con sangría")
        stmts = []
        while not self.accept("dedent"):
            if self.accept("nl"):
                continue
            stmts.extend(self.parse_stmt())
        return stmts

    def parse_stmt(self):
        tok = self.peek()
        self.check_unsupported()
        line = tok.line
        if tok.kind == "annot":
            self.err("anotación @%s dentro de una función" % tok.val)
        if tok.kind == "kw":
            v = tok.val
            if v == "if":
                self.next()
                branches = [(self.parse_expr(), None)]
                self.expect("op", ":")
                branches[0] = (branches[0][0], self.parse_block())
                orelse = None
                while self.at("kw", "elif"):
                    self.next()
                    c = self.parse_expr()
                    self.expect("op", ":")
                    branches.append((c, self.parse_block()))
                if self.accept("kw", "else"):
                    self.expect("op", ":")
                    orelse = self.parse_block()
                return [("if", branches, orelse, line)]
            if v == "while":
                self.next()
                c = self.parse_expr()
                self.expect("op", ":")
                return [("while", c, self.parse_block(), line)]
            if v == "for":
                self.next()
                var = self.expect("id").val
                if self.accept("op", ":"):
                    self.parse_type()
                self.expect("kw", "in")
                it = self.parse_expr()
                self.expect("op", ":")
                return [("for", var, it, self.parse_block(), line)]
            if v == "match":
                self.next()
                subject = self.parse_expr()
                self.expect("op", ":")
                self.expect("nl")
                self.expect("indent")
                arms = []
                while not self.accept("dedent"):
                    if self.accept("nl"):
                        continue
                    pats = []
                    while True:
                        if self.at("kw", "var"):
                            self.err("los patrones con `var` en match no están soportados")
                        if self.at("op", "[") or self.at("op", "{"):
                            self.err("los patrones de array o diccionario en match no están soportados")
                        if self.at("id", "_"):
                            self.next()
                            pats.append(None)
                        else:
                            pats.append(self.parse_expr())
                        if not self.accept("op", ","):
                            break
                    if self.at("id", "when"):
                        self.err("las guardas `when` no están soportadas")
                    self.expect("op", ":")
                    arms.append((pats, self.parse_block()))
                return [("match", subject, arms, line)]
        stmts = [self.parse_simple()]
        while self.accept("op", ";"):
            if self.at("nl"):
                break
            stmts.append(self.parse_simple())
        self.expect("nl", what="fin de línea")
        return stmts

    def parse_simple(self):
        tok = self.peek()
        line = tok.line
        self.check_unsupported()
        if tok.kind == "kw":
            v = tok.val
            if v in ("var", "const"):
                self.next()
                name = self.expect("id").val
                typ, init = None, None
                if self.accept("op", ":="):
                    init = self.parse_expr()
                    typ = {"int": "int", "float": "float"}.get(init[0])
                else:
                    if self.accept("op", ":"):
                        typ = self.parse_type()
                    if self.accept("op", "="):
                        init = self.parse_expr()
                return ("var", name, typ, init, line)
            if v == "pass":
                self.next()
                return ("pass", line)
            if v == "break":
                self.next()
                return ("break", line)
            if v == "continue":
                self.next()
                return ("continue", line)
            if v == "breakpoint":
                self.next()
                return ("pass", line)
            if v == "return":
                self.next()
                if self.at("nl") or self.at("op", ";") or self.at("dedent"):
                    return ("return", None, line)
                return ("return", self.parse_expr(), line)
            if v == "assert":
                self.next()
                self.expect("op", "(")
                depth = 1
                while depth:
                    t2 = self.next()
                    if t2.kind == "op" and t2.val == "(":
                        depth += 1
                    elif t2.kind == "op" and t2.val == ")":
                        depth -= 1
                return ("pass", line)
        e = self.parse_expr()
        tok = self.peek()
        if tok.kind == "op" and tok.val in ("=", "+=", "-=", "*=", "/=", "%=", "**=", "&=", "|=", "^=", "<<=", ">>="):
            self.next()
            if e[0] not in ("name", "attr", "index"):
                self.err("no se puede asignar a esta expresión", line)
            rhs = self.parse_expr()
            return ("assign", e, None if tok.val == "=" else tok.val[:-1], rhs, line)
        return ("expr", e, line)

    # ---- expressions
    def parse_expr(self):
        e = self.parse_or()
        if self.at("kw", "if"):
            line = self.next().line
            c = self.parse_or()
            self.expect("kw", "else")
            other = self.parse_expr()
            return ("tern", c, e, other, line)
        return e

    def parse_or(self):
        e = self.parse_and()
        while self.at("kw", "or") or self.at("op", "||"):
            self.next()
            e = ("or", e, self.parse_and())
        return e

    def parse_and(self):
        e = self.parse_not()
        while self.at("kw", "and") or self.at("op", "&&"):
            self.next()
            e = ("and", e, self.parse_not())
        return e

    def parse_not(self):
        if self.at("kw", "not") or self.at("op", "!"):
            self.next()
            return ("not", self.parse_not())
        return self.parse_cmp()

    def parse_cmp(self):
        e = self.parse_bor()
        while True:
            tok = self.peek()
            if tok.kind == "op" and tok.val in ("==", "!=", "<", "<=", ">", ">="):
                self.next()
                e = ("bin", tok.val, e, self.parse_bor(), tok.line)
            elif tok.kind == "kw" and tok.val == "in":
                self.next()
                e = ("bin", "in", e, self.parse_bor(), tok.line)
            elif tok.kind == "kw" and tok.val == "not" and self.peek(1).kind == "kw" and self.peek(1).val == "in":
                self.next()
                self.next()
                e = ("not", ("bin", "in", e, self.parse_bor(), tok.line))
            elif tok.kind == "kw" and tok.val == "is":
                self.err(UNSUPPORTED["is"])
            else:
                return e

    def _left(self, sub, ops):
        e = sub()
        while self.peek().kind == "op" and self.peek().val in ops:
            tok = self.next()
            e = ("bin", tok.val, e, sub(), tok.line)
        return e

    def parse_bor(self):
        return self._left(self.parse_bxor, ("|",))

    def parse_bxor(self):
        return self._left(self.parse_band, ("^",))

    def parse_band(self):
        return self._left(self.parse_shift, ("&",))

    def parse_shift(self):
        return self._left(self.parse_add, ("<<", ">>"))

    def parse_add(self):
        return self._left(self.parse_mul, ("+", "-"))

    def parse_mul(self):
        return self._left(self.parse_unary, ("*", "/", "%"))

    def parse_unary(self):
        tok = self.peek()
        if tok.kind == "op" and tok.val in ("-", "+", "~"):
            self.next()
            e = self.parse_unary()
            if tok.val == "+":
                return e
            if tok.val == "-" and e[0] in ("int", "float"):
                return (e[0], -e[1])
            return ("un", tok.val, e, tok.line)
        return self.parse_pow()

    def parse_pow(self):
        e = self.parse_postfix()
        if self.at("op", "**"):
            tok = self.next()
            return ("bin", "**", e, self.parse_unary(), tok.line)
        return e

    def parse_postfix(self):
        e = self.parse_primary()
        while True:
            tok = self.peek()
            if tok.kind == "op" and tok.val == "(":
                self.next()
                args = []
                while not self.accept("op", ")"):
                    args.append(self.parse_expr())
                    if not self.accept("op", ","):
                        self.expect("op", ")")
                        break
                e = ("call", e, args, tok.line)
            elif tok.kind == "op" and tok.val == ".":
                self.next()
                name = self.next()
                if name.kind not in ("id", "kw"):
                    self.err("se esperaba un nombre después de '.'")
                e = ("attr", e, name.val, tok.line)
            elif tok.kind == "op" and tok.val == "[":
                self.next()
                idx = self.parse_expr()
                self.expect("op", "]")
                e = ("index", e, idx, tok.line)
            elif tok.kind == "kw" and tok.val == "as":
                self.next()
                self.parse_type()
            else:
                return e

    def parse_primary(self):
        tok = self.next()
        k, v = tok.kind, tok.val
        if k == "int":
            return ("int", v)
        if k == "float":
            return ("float", v)
        if k == "str":
            return ("str", v)
        if k == "node":
            return ("node", v, tok.line)
        if k == "id":
            return ("name", v, tok.line)
        if k == "kw":
            if v == "true":
                return ("bool", True)
            if v == "false":
                return ("bool", False)
            if v == "null":
                return ("nil",)
            if v == "self":
                return ("self",)
            if v == "func":
                self.err("las funciones lambda no están soportadas", tok.line)
            if v in UNSUPPORTED:
                self.err(UNSUPPORTED[v], tok.line)
        if k == "op" and v == "(":
            e = self.parse_expr()
            self.expect("op", ")")
            return e
        if k == "op" and v == "[":
            items = []
            while not self.accept("op", "]"):
                items.append(self.parse_expr())
                if not self.accept("op", ","):
                    self.expect("op", "]")
                    break
            return ("array", items, tok.line)
        if k == "op" and v == "{":
            self.err("los diccionarios no están soportados todavía: usa arrays o variables", tok.line)
        self.err("no se esperaba %r" % v if v is not None else "expresión incompleta", tok.line)


# ------------------------------------------------------------------ code generation
class Module:
    """Everything the scene's scripts share: names, constants, code."""

    def __init__(self):
        self.names, self.name_ids = [], {}
        self.consts, self.const_ids = [], {}
        self.code = bytearray()
        self.lines = []                     # (pc, line)
        self.funcs = []                     # dicts
        self.scripts = []                   # dicts
        self.members = []                   # name ids
        self.signals = []                   # name ids

    def name(self, s):
        if s not in self.name_ids:
            self.name_ids[s] = len(self.names)
            self.names.append(s)
        return self.name_ids[s]

    def const(self, typ, val):
        key = (typ, val)
        if key not in self.const_ids:
            self.const_ids[key] = len(self.consts)
            self.consts.append(key)
        return self.const_ids[key]


def fx(v):
    r = int(round(v * FX))
    return max(-0x80000000, min(0x7FFFFFFF, r))


class FuncGen:
    def __init__(self, sc, func_idx, nparams, line):
        self.sc = sc
        self.m = sc.m
        self.idx = func_idx
        self.scopes = [{}]
        self.nlocals = 0
        self.loops = []                     # (continue_target or None, [break patch positions], [continue patches])
        self.line = line

    def err(self, msg, line=None):
        raise CompileError(self.sc.path, line or self.line, msg)

    # ---- emit
    def emit(self, op, *args):
        code = self.m.code
        code.append(OP[op])
        for f, a in zip(OPERANDS[op], args):
            code += struct.pack({"b": "<B", "h": "<H", "i": "<i", "w": "<I"}[f], a)
        return len(code)

    def emit_jump(self, op, *pre):
        self.emit(op, *pre, 0)
        return len(self.m.code) - 4         # patch position

    def patch(self, at, target=None):
        struct.pack_into("<I", self.m.code, at, len(self.m.code) if target is None else target)

    def here(self):
        return len(self.m.code)

    def mark_line(self, line):
        self.line = line
        lines = self.m.lines
        if not lines or lines[-1][1] != line:
            lines.append((self.here(), line))

    # ---- locals
    def declare(self, name, typ=None):
        if self.nlocals >= 250:
            self.err("demasiadas variables locales en una función (máx. 250)")
        slot = self.nlocals
        self.nlocals += 1
        self.scopes[-1][name] = (slot, typ)
        return slot

    def hidden(self):
        return self.declare("@%d" % self.nlocals)

    def lookup_local(self, name):
        for sc in reversed(self.scopes):
            if name in sc:
                return sc[name]
        return None

    # ---- statements
    def block(self, stmts):
        self.scopes.append({})
        for s in stmts:
            self.stmt(s)
        self.scopes.pop()

    def stmt(self, s):
        kind = s[0]
        line = s[-1]
        self.mark_line(line)
        if kind == "pass":
            return
        if kind == "expr":
            self.expr(s[1])
            self.emit("POP")
        elif kind == "var":
            _, name, typ, init, _ = s
            if init is not None:
                self.expr(init)
            else:
                self.default_value(typ)
            self.convert(typ)
            slot = self.declare(name, typ)
            self.emit("STORE_LOCAL", slot)
        elif kind == "assign":
            _, target, op, rhs, _ = s
            self.assign(target, rhs, op)
        elif kind == "return":
            if s[1] is None:
                self.emit("RETURN_NIL")
            else:
                self.expr(s[1])
                self.emit("RETURN")
        elif kind == "if":
            _, branches, orelse, _ = s
            ends = []
            for cond, body in branches:
                self.cond(cond)
                nxt = self.emit_jump("JMP_IF_FALSE")
                self.block(body)
                ends.append(self.emit_jump("JMP"))
                self.patch(nxt)
            if orelse:
                self.block(orelse)
            for e in ends:
                self.patch(e)
        elif kind == "while":
            _, cond, body, _ = s
            top = self.here()
            self.cond(cond)
            out = self.emit_jump("JMP_IF_FALSE")
            self.loops.append((top, [out], []))
            self.block(body)
            self.emit("JMP", top)
            _, breaks, _ = self.loops.pop()
            for b in breaks:
                self.patch(b)
        elif kind == "for":
            self.for_stmt(s)
        elif kind == "match":
            _, subject, arms, _ = s
            self.scopes.append({})
            tmp = self.hidden()
            self.expr(subject)
            self.emit("STORE_LOCAL", tmp)
            ends = []
            for pats, body in arms:
                if None in pats:
                    self.block(body)
                    ends.append(self.emit_jump("JMP"))
                    break
                hits = []
                for p in pats:
                    self.emit("LOAD_LOCAL", tmp)
                    self.expr(p)
                    self.emit("EQ")
                    hits.append(self.emit_jump("JMP_IF_TRUE"))
                skip = self.emit_jump("JMP")
                for h in hits:
                    self.patch(h)
                self.block(body)
                ends.append(self.emit_jump("JMP"))
                self.patch(skip)
            for e in ends:
                self.patch(e)
            self.scopes.pop()
        elif kind == "break":
            if not self.loops:
                self.err("break fuera de un bucle")
            self.loops[-1][1].append(self.emit_jump("JMP"))
        elif kind == "continue":
            if not self.loops:
                self.err("continue fuera de un bucle")
            top, _, conts = self.loops[-1]
            if top is None:
                conts.append(self.emit_jump("JMP"))
            else:
                self.emit("JMP", top)
        else:
            self.err("instrucción no soportada: %s" % kind)

    def for_stmt(self, s):
        _, var, it, body, line = s
        self.scopes.append({})
        if it[0] == "call" and it[1][0] == "name" and it[1][1] == "range" and not self.resolves(it[1][1]):
            args = it[2]
            if not 1 <= len(args) <= 3:
                self.err("range() admite de 1 a 3 argumentos")
            counter, end, step = self.hidden(), self.hidden(), self.hidden()
            start_e, end_e, step_e = (("int", 0), args[0], ("int", 1)) if len(args) == 1 else \
                (args[0], args[1], args[2] if len(args) == 3 else ("int", 1))
            self.expr(start_e)
            self.emit("STORE_LOCAL", counter)
            self.expr(end_e)
            self.emit("STORE_LOCAL", end)
            self.expr(step_e)
            self.emit("STORE_LOCAL", step)
            v = self.declare(var, None)
            top = self.here()
            out = self.emit_jump("FOR_RANGE", counter, end, step, v)
            self.loops.append((None, [out], []))
            self.block(body)
            _, breaks, conts = self.loops.pop()
            for c in conts:
                self.patch(c)
            self.emit("LOAD_LOCAL", counter)
            self.emit("LOAD_LOCAL", step)
            self.emit("ADD")
            self.emit("STORE_LOCAL", counter)
            self.emit("JMP", top)
            for b in breaks:
                self.patch(b)
        else:
            cont, idx = self.hidden(), self.hidden()
            self.expr(it)
            self.emit("STORE_LOCAL", cont)
            self.emit("PUSH_INT", 0)
            self.emit("STORE_LOCAL", idx)
            v = self.declare(var, None)
            top = self.here()
            out = self.emit_jump("ITER_NEXT", cont, idx, v)
            self.loops.append((top, [out], []))
            self.block(body)
            self.emit("JMP", top)
            _, breaks, _ = self.loops.pop()
            for b in breaks:
                self.patch(b)
        self.scopes.pop()

    def default_value(self, typ):
        if typ == "int":
            self.emit("PUSH_INT", 0)
        elif typ == "float":
            self.emit("PUSH_FLOAT", 0)
        elif typ == "bool":
            self.emit("PUSH_FALSE")
        elif typ in ("String", "StringName"):
            self.emit("PUSH_CONST", self.m.const(T_STRING, ""))
        elif typ in ("Vector3", "Vector3i"):
            self.emit("PUSH_CONST", self.m.const(T_VEC3, (0, 0, 0)))
        elif typ in ("Vector2", "Vector2i"):
            self.emit("PUSH_CONST", self.m.const(T_VEC2, (0, 0)))
        elif typ == "Array":
            self.emit("MAKE_ARRAY", 0)
        else:
            self.emit("PUSH_NIL")

    def convert(self, typ):
        if typ == "int":
            self.emit("TO_INT")
        elif typ == "float":
            self.emit("TO_FLOAT")

    # ---- names
    def resolves(self, name):
        return self.lookup_local(name) is not None or name in self.sc.member_idx

    def resolve(self, name, line):
        loc = self.lookup_local(name)
        if loc is not None:
            return ("local",) + loc
        if name in self.sc.member_idx:
            return ("member", self.sc.member_idx[name], self.sc.member_type.get(name))
        if name in self.sc.consts:
            return ("const", self.sc.consts[name])
        if name in GLOBAL_CONSTS:
            return ("const", ("float", GLOBAL_CONSTS[name]))
        if name in self.sc.enums:
            return ("enum", self.sc.enums[name])
        if name in self.sc.signals:
            return ("signal", name)
        if name in self.sc.func_idx:
            return ("func", self.sc.func_idx[name])
        if name in SINGLETONS:
            return ("singleton", SINGLETONS[name])
        if name in NODE_PROPS:
            return ("selfprop", name)
        if name in VEC_CONSTS:
            return ("type", name)
        return None

    # ---- assignment (see the README: value types are written back up the chain)
    def assign(self, target, rhs, op):
        binop = {"+": "ADD", "-": "SUB", "*": "MUL", "/": "DIV", "%": "MOD", "**": "POW", "&": "BAND",
                 "|": "BOR", "^": "BXOR", "<<": "SHL", ">>": "SHR"}.get(op)

        def leaf(load_current):
            if binop:
                load_current()
                self.expr(rhs)
                self.emit(binop)
            else:
                self.expr(rhs)
        self._assign(target, leaf)

    def _assign(self, t, leaf):
        kind = t[0]
        if kind == "name":
            r = self.resolve(t[1], t[2])
            if r is None:
                self.err("identificador desconocido: %s" % t[1], t[2])
            if r[0] == "local":
                slot, typ = r[1], r[2]
                leaf(lambda: self.emit("LOAD_LOCAL", slot))
                self.convert(typ)
                self.emit("STORE_LOCAL", slot)
            elif r[0] == "member":
                idx, typ = r[1], r[2]
                leaf(lambda: self.emit("LOAD_MEMBER", idx))
                self.convert(typ)
                self.emit("STORE_MEMBER", idx)
            elif r[0] == "selfprop":
                n = self.m.name(t[1])
                self.emit("PUSH_SELF")
                leaf(lambda: (self.emit("DUP"), self.emit("GET_PROP", n)))
                self.emit("SET_PROP", n)
                self.emit("POP")
            else:
                self.err("no se puede asignar a %s" % t[1], t[2])
        elif kind == "attr":
            obj, name, line = t[1], t[2], t[3]
            if obj[0] == "self" and name in self.sc.member_idx:
                return self._assign(("name", name, line), leaf)
            n = self.m.name(name)

            def inner():
                leaf(lambda: (self.emit("DUP"), self.emit("GET_PROP", n)))
                self.emit("SET_PROP", n)
            self._update(obj, inner)
        elif kind == "index":
            obj, idx = t[1], t[2]

            def inner():
                self.expr(idx)
                leaf(lambda: (self.emit("DUP2"), self.emit("GET_INDEX")))
                self.emit("SET_INDEX")
            self._update(obj, inner)
        else:
            self.err("no se puede asignar a esta expresión")

    def _update(self, obj, inner):
        """Push obj, let inner() turn it into its modified self, then store it back if it can be stored."""
        storable = obj[0] in ("attr", "index") or (obj[0] == "name" and (self.resolve(obj[1], obj[2]) or ("?",))[0]
                                                   in ("local", "member", "selfprop"))
        if storable:
            self._assign(obj, lambda load_current: (load_current(), inner()))
        else:
            self.expr(obj)
            inner()
            self.emit("POP")

    # ---- expressions
    def cond(self, e):
        self.expr(e)

    def expr(self, e):
        kind = e[0]
        if kind == "int":
            v = e[1]
            if not -0x80000000 <= v <= 0xFFFFFFFF:
                self.err("entero fuera del rango de 32 bits: %d" % v)
            self.emit("PUSH_INT", v - (1 << 32) if v > 0x7FFFFFFF else v)
        elif kind == "float":
            if abs(e[1]) >= 524288:
                self.err("float fuera del rango de punto fijo 20.12 (±524288): %g" % e[1])
            self.emit("PUSH_FLOAT", fx(e[1]))
        elif kind == "str":
            self.emit("PUSH_CONST", self.m.const(T_STRING, e[1]))
        elif kind == "bool":
            self.emit("PUSH_TRUE" if e[1] else "PUSH_FALSE")
        elif kind == "nil":
            self.emit("PUSH_NIL")
        elif kind == "self":
            self.emit("PUSH_SELF")
        elif kind == "node":
            self.emit("GET_NODE", self.m.const(T_STRING, e[1]))
        elif kind == "array":
            for it in e[1]:
                self.expr(it)
            self.emit("MAKE_ARRAY", len(e[1]))
        elif kind == "name":
            self.name_expr(e)
        elif kind == "attr":
            obj, name, line = e[1], e[2], e[3]
            if obj[0] == "name":
                r = self.resolve(obj[1], obj[2])
                if r and r[0] == "enum":
                    if name not in r[1]:
                        self.err("%s no tiene el valor %s" % (obj[1], name), line)
                    return self.emit("PUSH_INT", r[1][name])
                if r and r[0] == "type":
                    consts = VEC_CONSTS[obj[1]]
                    if name not in consts:
                        self.err("%s.%s no está soportado" % (obj[1], name), line)
                    v = consts[name]
                    return self.emit("PUSH_CONST", self.m.const(T_VEC3 if len(v) == 3 else T_VEC2,
                                                                tuple(fx(x) for x in v)))
            if obj[0] == "self" and name in self.sc.member_idx:
                return self.emit("LOAD_MEMBER", self.sc.member_idx[name])
            self.expr(obj)
            self.emit("GET_PROP", self.m.name(name))
        elif kind == "index":
            self.expr(e[1])
            self.expr(e[2])
            self.emit("GET_INDEX")
        elif kind == "un":
            self.expr(e[2])
            self.emit({"-": "NEG", "~": "BNOT"}[e[1]])
        elif kind == "not":
            self.expr(e[1])
            self.emit("NOT")
        elif kind == "and" or kind == "or":
            self.expr(e[1])
            j1 = self.emit_jump("JMP_IF_FALSE" if kind == "and" else "JMP_IF_TRUE")
            self.expr(e[2])
            j2 = self.emit_jump("JMP_IF_FALSE" if kind == "and" else "JMP_IF_TRUE")
            self.emit("PUSH_TRUE" if kind == "and" else "PUSH_FALSE")
            end = self.emit_jump("JMP")
            self.patch(j1)
            self.patch(j2)
            self.emit("PUSH_FALSE" if kind == "and" else "PUSH_TRUE")
            self.patch(end)
        elif kind == "tern":
            _, c, a, b, _ = e
            self.expr(c)
            j = self.emit_jump("JMP_IF_FALSE")
            self.expr(a)
            end = self.emit_jump("JMP")
            self.patch(j)
            self.expr(b)
            self.patch(end)
        elif kind == "bin":
            _, op, a, b, line = e
            self.expr(a)
            self.expr(b)
            self.emit({"+": "ADD", "-": "SUB", "*": "MUL", "/": "DIV", "%": "MOD", "**": "POW", "&": "BAND",
                       "|": "BOR", "^": "BXOR", "<<": "SHL", ">>": "SHR", "==": "EQ", "!=": "NE", "<": "LT",
                       "<=": "LE", ">": "GT", ">=": "GE", "in": "IN"}[op])
        elif kind == "call":
            self.call(e)
        else:
            self.err("expresión no soportada: %s" % kind)

    def name_expr(self, e):
        name, line = e[1], e[2]
        r = self.resolve(name, line)
        if r is None:
            self.err("identificador desconocido: %s" % name, line)
        k = r[0]
        if k == "local":
            self.emit("LOAD_LOCAL", r[1])
        elif k == "member":
            self.emit("LOAD_MEMBER", r[1])
        elif k == "const":
            self.expr(r[1])
        elif k == "signal":
            self.emit("PUSH_SIGNAL", self.m.name(name))
        elif k == "func":
            self.emit("PUSH_CALLABLE", r[1])
        elif k == "singleton":
            self.emit("PUSH_SINGLETON", r[1])
        elif k == "selfprop":
            self.emit("PUSH_SELF")
            self.emit("GET_PROP", self.m.name(name))
        else:
            self.err("%s no es un valor" % name, line)

    def call(self, e):
        _, callee, args, line = e
        if len(args) > 255:
            self.err("demasiados argumentos")
        if callee[0] == "name":
            name = callee[1]
            r = self.resolve(name, line)
            if r and r[0] in ("local", "member"):
                self.err("%s no es una función (para llamar a un Callable usa %s.call())" % (name, name), line)
            if r and r[0] == "func":
                for a in args:
                    self.expr(a)
                return self.emit("CALL_FUNC", r[1], len(args))
            if name == "range":
                self.err("range() solo se puede usar en un for", line)
            if name in BUILTIN_FUNCS:
                for a in args:
                    self.expr(a)
                return self.emit("CALL_BUILTIN", self.m.name(name), len(args))
            if name in NODE_METHODS:
                self.emit("PUSH_SELF")
                for a in args:
                    self.expr(a)
                return self.emit("CALL_METHOD", self.m.name(name), len(args))
            if name in ("load", "preload"):
                self.err(UNSUPPORTED["preload"], line)
            self.err("función desconocida: %s" % name, line)
        if callee[0] == "attr":
            obj, mname = callee[1], callee[2]
            if obj[0] == "self" and mname in self.sc.func_idx:
                for a in args:
                    self.expr(a)
                return self.emit("CALL_FUNC", self.sc.func_idx[mname], len(args))
            if obj[0] == "name" and obj[1] in VEC_CONSTS and (self.resolve(obj[1], line) or ("?",))[0] == "type":
                self.err("%s.%s() no está soportado" % (obj[1], mname), line)
            self.expr(obj)
            for a in args:
                self.expr(a)
            return self.emit("CALL_METHOD", self.m.name(mname), len(args))
        self.err("solo se pueden llamar funciones por su nombre", line)


class ScriptGen:
    def __init__(self, m, path, src):
        self.m = m
        self.path = path
        self.cls = Parser(lex(src, path), path).parse_class()

    def declare(self):
        """First pass: members, functions and constants, so scripts can call each other's functions."""
        c = self.cls
        self.member_idx, self.member_type = {}, {}
        for mem in c["members"]:
            if mem["name"] in self.member_idx:
                raise CompileError(self.path, mem["line"], "variable repetida: %s" % mem["name"])
            if len(self.member_idx) >= 250:
                raise CompileError(self.path, mem["line"], "demasiadas variables en un script (máx. 250)")
            self.member_idx[mem["name"]] = len(self.member_idx)
            self.member_type[mem["name"]] = mem["type"]
        self.consts = {}
        for k in c["consts"]:
            if k["init"] is None or k["init"][0] not in ("int", "float", "str", "bool", "nil"):
                # a constant with a computed value: treated as a read-only member
                self.member_idx[k["name"]] = len(self.member_idx)
                self.member_type[k["name"]] = k["type"]
                c["members"].append(dict(k, export=False, onready=False))
            else:
                self.consts[k["name"]] = k["init"] if k["type"] != "float" or k["init"][0] != "int" \
                    else ("float", float(k["init"][1]))
        self.enums = {}
        for name, vals in c["enums"]:
            if name:
                self.enums[name] = vals
            else:
                for kk, v in vals.items():
                    self.consts[kk] = ("int", v)
        self.signals = set(c["signals"])
        self.func_idx = {}
        self.first_func = len(self.m.funcs)
        names = [f["name"] for f in c["funcs"]] + ["@init", "@onready"]
        for i, n in enumerate(names):
            if n in self.func_idx:
                f = c["funcs"][i]
                raise CompileError(self.path, f["line"], "función repetida: %s" % n)
            self.func_idx[n] = self.first_func + i
            self.m.funcs.append(None)

    def generate(self, script_idx):
        m = self.m
        c = self.cls
        for f in c["funcs"]:
            self.gen_func(f, script_idx)
        for which, onready in (("@init", False), ("@onready", True)):
            g = FuncGen(self, self.func_idx[which], 0, 1)
            start = g.here()
            first_line = len(m.lines)
            for mem in c["members"]:
                if mem.get("onready", False) != onready:
                    continue
                g.mark_line(mem["line"])
                if mem["init"] is not None:
                    g.expr(mem["init"])
                elif onready:
                    continue
                else:
                    g.default_value(mem["type"])
                g.convert(mem["type"])
                g.emit("STORE_MEMBER", self.member_idx[mem["name"]])
            g.emit("RETURN_NIL")
            m.funcs[self.func_idx[which]] = {"name": m.name(which), "nparams": 0, "nlocals": g.nlocals,
                                             "code": start, "first_line": first_line,
                                             "line_count": len(m.lines) - first_line, "script": script_idx}
        rec = {"name": m.name(self.path), "first_member": len(m.members), "member_count": len(self.member_idx),
               "first_func": self.first_func, "func_count": len(self.func_idx),
               "first_signal": len(m.signals), "signal_count": len(self.signals)}
        for name in sorted(self.member_idx, key=self.member_idx.get):
            m.members.append(m.name(name))
        for s in sorted(self.signals):
            m.signals.append(m.name(s))
        m.scripts.append(rec)

    def gen_func(self, f, script_idx):
        m = self.m
        g = FuncGen(self, self.func_idx[f["name"]], len(f["params"]), f["line"])
        start = g.here()
        first_line = len(m.lines)
        g.mark_line(f["line"])
        for pname, ptype, _ in f["params"]:
            g.declare(pname, ptype)
        # defaults: JMP_IF_ARGC_GT i skips the default of parameter i when the caller passed it
        for i, (pname, ptype, default) in enumerate(f["params"]):
            if default is not None:
                j = g.emit_jump("JMP_IF_ARGC_GT", i)
                g.expr(default)
                g.convert(ptype)
                g.emit("STORE_LOCAL", i)
                g.patch(j)
            elif ptype in ("int", "float"):
                g.emit("LOAD_LOCAL", i)
                g.convert(ptype)
                g.emit("STORE_LOCAL", i)
        g.block(f["body"])
        g.emit("RETURN_NIL")
        required = sum(1 for p in f["params"] if p[2] is None)
        m.funcs[self.func_idx[f["name"]]] = {"name": m.name(f["name"]), "nparams": len(f["params"]),
                                             "required": required, "nlocals": g.nlocals, "code": start,
                                             "first_line": first_line, "line_count": len(m.lines) - first_line,
                                             "script": script_idx}


# ------------------------------------------------------------------ module file
VERSION = 1


def build_module(scripts, insts, conns, actions):
    """scripts: [(path, source)]; insts: [(node, script index, {member: value})];
    conns: [(src node, signal, target node, method)]; actions: {name: DS key mask}.
    Returns the module bytes, or raises CompileError."""
    m = Module()
    for name in ("_ready", "_process", "@init", "@onready"):
        m.name(name)
    gens = [ScriptGen(m, path, src) for path, src in scripts]
    for g in gens:
        g.declare()
    for i, g in enumerate(gens):
        g.generate(i)

    overrides = []
    inst_recs = []
    for node, si, values in insts:
        g = gens[si]
        first = len(overrides)
        for k, v in values.items():
            if k not in g.member_idx:
                continue
            typ = g.member_type.get(k)
            if typ == "float" and isinstance(v, (int, bool)) or typ is None and isinstance(v, int) and \
                    any(mem["name"] == k and mem["init"] and mem["init"][0] == "float" for mem in g.cls["members"]):
                v = float(v)            # JSON writes 5.0 as 5
            elif typ == "int" and isinstance(v, float):
                v = int(v)
            c = value_const(m, v)
            if c is not None:
                overrides.append((g.member_idx[k], c))
        inst_recs.append((node, si, first, len(overrides) - first))
    conn_recs = [(s, m.name(sig), t, m.name(meth)) for s, sig, t, meth in conns]
    action_recs = [(m.name(a), mask) for a, mask in sorted(actions.items())]

    # string pool
    pool = bytearray()
    str_off = {}

    def s_off(s):
        if s not in str_off:
            str_off[s] = len(pool)
            pool.extend(s.encode("utf-8") + b"\0")
        return str_off[s]

    name_recs = b"".join(struct.pack("<I", s_off(n)) for n in m.names)
    const_recs = bytearray()
    for typ, val in m.consts:
        if typ == T_STRING:
            const_recs += struct.pack("<B3xiii", typ, s_off(val), len(val.encode("utf-8")), 0)
        elif typ in (T_VEC2, T_VEC3):
            v = list(val) + [0] * (3 - len(val))
            const_recs += struct.pack("<B3xiii", typ, *v)
        else:
            const_recs += struct.pack("<B3xiii", typ, int(val), 0, 0)
    script_recs = b"".join(struct.pack("<HHHHHHHH", s["name"], s["member_count"], s["first_member"],
                                       s["func_count"], s["first_func"], s["signal_count"], s["first_signal"], 0)
                           for s in m.scripts)
    func_recs = b"".join(struct.pack("<HBBIIHBB", f["name"], f["nparams"], f["nlocals"], f["code"], f["first_line"],
                                     f["line_count"], f["script"], f.get("required", 0))
                         for f in m.funcs)
    member_recs = b"".join(struct.pack("<H", n) for n in m.members)
    signal_recs = b"".join(struct.pack("<H", n) for n in m.signals)
    line_recs = b"".join(struct.pack("<II", pc, ln) for pc, ln in m.lines)
    inst_b = b"".join(struct.pack("<hHHH", *r) for r in inst_recs)
    over_b = b"".join(struct.pack("<HH", *r) for r in overrides)
    conn_b = b"".join(struct.pack("<hHhH", *r) for r in conn_recs)
    act_b = b"".join(struct.pack("<HHI", n, 0, mask) for n, mask in action_recs)

    sections = [(len(m.names), name_recs), (len(m.consts), const_recs), (len(m.scripts), script_recs),
                (len(m.funcs), func_recs), (len(m.members), member_recs), (len(m.signals), signal_recs),
                (len(m.code), bytes(m.code)), (len(m.lines), line_recs), (len(inst_recs), inst_b),
                (len(overrides), over_b), (len(conn_recs), conn_b), (len(action_recs), act_b),
                (len(pool), bytes(pool))]
    head = 8 + 8 * len(sections)
    out = bytearray(b"GDSB" + struct.pack("<I", VERSION))
    body = bytearray()
    for count, data in sections:
        while (head + len(body)) % 4:
            body.append(0)
        out += struct.pack("<II", count, head + len(body))
        body += data
    out += body
    return bytes(out)


def value_const(m, v):
    """A constant for an @export value from the exporter's JSON (None if the type is not supported)."""
    if v is None:
        return m.const(T_NIL, 0)
    if isinstance(v, bool):
        return m.const(T_BOOL, int(v))
    if isinstance(v, int):
        return m.const(T_INT, v)
    if isinstance(v, float):
        return m.const(T_FLOAT, fx(v))
    if isinstance(v, str):
        return m.const(T_STRING, v)
    if isinstance(v, dict) and v.get("type") in ("Vector3", "Vector2"):
        vals = tuple(fx(x) for x in v["v"])
        return m.const(T_VEC3 if len(vals) == 3 else T_VEC2, vals)
    return None


def ops_header():
    lines = ["// Generated by tools/gdsc.py --ops-header: the bytecode the GDSi script compiler emits.",
             "#pragma once", "", "enum {"]
    for name, fmt in OPS:
        lines.append("    OP_%s,%s" % (name, ("  // " + fmt) if fmt else ""))
    lines += ["    OP_COUNT", "};", "", "#define GDS_MODULE_VERSION %d" % VERSION, ""]
    return "\n".join(lines)


if __name__ == "__main__":
    if sys.argv[1:] == ["--ops-header"]:
        print(ops_header())
    elif len(sys.argv) >= 3 and sys.argv[1] == "--check":
        try:
            data = build_module([(p, open(p).read()) for p in sys.argv[2:]], [], [], {})
            print("ok: %d bytes" % len(data))
        except CompileError as e:
            print(e)
            sys.exit(1)
    else:
        print(__doc__)
