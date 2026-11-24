#!/usr/bin/env python3
"""Generates the Bot API modules from the community machine-readable spec
(https://github.com/PaulSonOfLars/telegram-bot-api-spec):

  src/tg/gen/types.cppm    module cbot.tg.types    every type
  src/tg/gen/methods.cppm      module cbot.tg.methods     every method as a params struct
  src/tg/gen/api_methods.cppm  partition cbot.tg.api:methods  api.send_message({...}) & co, declared
  src/tg/gen/methods.cpp       module cbot.tg.api          ...and defined here, so every method's JSON is
                                                           instantiated once, in the library

  python tools/gen_botapi.py [spec.json | URL]      (run from lib/)

Mapping: names snake_case (`from` -> `from_`); Integer -> int64, Float -> double, InputFile and
"attach://" strings -> input_file, "Integer or String" -> chat_id_t, other unions -> std::variant;
optional fields -> std::optional; discriminator fields ("must be photo") -> static json_type/json_tag;
fields that would make a type contain itself -> std::shared_ptr<const T>.
"""
import json, keyword, re, sys, urllib.request
from pathlib import Path

SPEC_URL = ('https://raw.githubusercontent.com/PaulSonOfLars/telegram-bot-api-spec/'
            '595e3b021c463c6e41dafa58c889b04179f81db8/api.json')
OUT = Path(__file__).resolve().parent.parent / 'src' / 'tg' / 'gen'

CPP_KEYWORDS = {'alignas', 'alignof', 'and', 'asm', 'auto', 'bool', 'break', 'case', 'catch', 'char',
                'class', 'const', 'continue', 'default', 'delete', 'do', 'double', 'else', 'enum',
                'explicit', 'export', 'extern', 'false', 'float', 'for', 'friend', 'goto', 'if', 'inline',
                'int', 'long', 'module', 'import', 'mutable', 'namespace', 'new', 'not', 'operator', 'or',
                'private', 'protected', 'public', 'register', 'return', 'short', 'signed', 'sizeof',
                'static', 'struct', 'switch', 'template', 'this', 'throw', 'true', 'try', 'typedef',
                'typename', 'union', 'unsigned', 'using', 'virtual', 'void', 'volatile', 'while',
                'requires', 'concept', 'co_await', 'co_return', 'co_yield', 'xor', 'final', 'override'}
TAG_KEYS = ('type', 'status', 'source')
TAG_RE = re.compile(r'(?:must be|always)\s+["“*]?([a-z0-9_]+)["”*]?\.?$')
ALIASES = {'MaybeInaccessibleMessage': 'Message'}  # InaccessibleMessage is a Message with date 0
SCALARS = {'Integer': 'std::int64_t', 'Float': 'double', 'String': 'std::string', 'Boolean': 'bool',
           'InputFile': 'tg::input_file'}


def snake(name):
    s = re.sub(r'(?<=[a-z0-9])(?=[A-Z])', '_', name)
    return re.sub(r'(?<=[A-Z])(?=[A-Z][a-z])', '_', s).lower()


def member(name, owner):
    return name + '_' if name in CPP_KEYWORDS or name == owner else name


def first_sentence(desc):
    text = (desc or [''])[0]
    m = re.match(r'(.+?\.)(\s|$)', text)
    return (m.group(1) if m else text).strip()


class Gen:
    def __init__(self, spec):
        self.spec = spec
        self.types = {k: v for k, v in spec['types'].items() if k not in ALIASES and k != 'InputFile'}
        self.unions = {k: v['subtypes'] for k, v in self.types.items() if 'subtypes' in v}
        # self-recursive unions (RichText) become classes deriving from their variant
        self.wrapped = {u for u, subs in self.unions.items() if f'Array of {u}' in subs}
        self.tags = {}  # type -> (key, value)
        for name, t in self.types.items():
            for f in t.get('fields', []):
                m = TAG_RE.search(f['description'])
                if f['name'] in TAG_KEYS and f['types'] == ['String'] and m:
                    self.tags[name] = (f['name'], m.group(1))
                    break
        for u, subs in self.unions.items():
            keys = {self.tags[s][0] if s in self.tags else None for s in subs if s in self.types}
            if len(keys) > 1:
                sys.exit(f'union {u}: mixed discriminators {keys}')
        self.indirect = set()  # (type, field)
        self.order = []

    # --- type expressions: (C++ text, hard dependencies that must be complete first) ---
    def one(self, t, attach=False):
        if t.startswith('Array of '):
            inner, _ = self.one(t[len('Array of '):])
            return f'std::vector<{inner}>', set()
        t = ALIASES.get(t, t)
        if t == 'String' and attach:
            return 'tg::input_file', set()
        if t in SCALARS:
            return SCALARS[t], set()
        if t not in self.types:
            sys.exit(f'unknown type {t}')
        return f'tg::{snake(t)}', {t}

    def expr(self, types, attach=False):
        if types == ['Integer', 'String']:
            return 'tg::chat_id_t', set()
        if sorted(types) == ['InputFile', 'String']:
            return 'tg::input_file', set()
        if len(types) == 1:
            return self.one(types[0], attach)
        if all(t.startswith('Array of ') for t in types):
            # "Array of A | Array of B" (sendMediaGroup): one array of the smallest union holding them,
            # since Telegram mixes photos and videos in one album
            inner = {t[len('Array of '):] for t in types}
            fits = sorted((len(s), u) for u, s in self.unions.items() if inner <= set(s))
            if fits:
                return f'std::vector<tg::{snake(fits[0][1])}>', set()
        parts = [self.one(t) for t in types]
        return f'std::variant<{", ".join(p for p, _ in parts)}>', set().union(*(d for _, d in parts))

    def fields(self, name):
        tag = self.tags.get(name)
        out = []
        for f in self.types[name].get('fields', []):
            if tag and f['name'] == tag[0]:
                continue
            text, deps = self.expr(f['types'], attach='attach://' in f['description'])
            out.append((f, text, deps))
        return out

    # --- ordering: depth-first, a field that would close a cycle becomes shared_ptr ---
    def alternatives(self, u):
        return [s for s in self.unions[u] if s in self.types]

    def reaches_gray(self, t, state, seen):
        if state.get(t) == 'gray':
            return True
        if t in self.unions and state.get(t) != 'black' and t not in seen:
            seen.add(t)
            return any(self.reaches_gray(a, state, seen) for a in self.alternatives(t))
        return False

    def visit(self, t, state):
        if state.get(t):
            return
        if t in self.unions and t not in self.wrapped:  # plain alias: nothing to emit, order alternatives
            for a in self.alternatives(t):
                self.visit(a, state)
            return
        state[t] = 'gray'
        if t in self.wrapped:
            for a in self.alternatives(t):
                if state.get(a) == 'gray':
                    sys.exit(f'{t}: alternative {a} closes a cycle')
                self.visit(a, state)
        else:
            for f, _, deps in self.fields(t):
                if any(self.reaches_gray(d, state, set()) for d in deps):
                    self.indirect.add((t, f['name']))
                    continue
                for d in deps:
                    self.visit(d, state)
        state[t] = 'black'
        self.order.append(t)

    # --- output ---
    def variant_of(self, u):
        return f'std::variant<{", ".join(self.one(s)[0] for s in self.unions[u])}>'

    def struct(self, name, extra=(), method=None):
        lines = []
        doc = first_sentence((method or self.types[name]).get('description'))
        if doc:
            lines.append(f'// {doc}')
        sname = snake(name)
        lines.append(f'struct {sname} {{')
        lines.extend(f'  {e}' for e in extra)
        if name in self.tags:
            key, value = self.tags[name]
            lines.append(f'  static constexpr std::string_view json_type = "{value}";')
            if key != 'type':
                lines.append(f'  static constexpr std::string_view json_tag = "{key}";')
        fields = self.method_fields(method) if method else self.fields(name)
        for f, text, deps in fields:
            if (name, f['name']) in self.indirect:
                text = f'std::shared_ptr<const {text}>'
            elif not f['required'] and deps and not method:
                # an optional Bot API object goes on the heap: an update carries one of ~30 kinds,
                # and holding all of them by value made tg::update 274 KB
                text = f'cbot::boxed<{text}>'
            elif not f['required']:
                text = f'std::optional<{text}>'
            # `= {}` only on scalars: on ~2500 class-type members it costs GCC a minute of overload
            # resolution per file; class members are value-initialized by T{} / designated init anyway
            init = ' = {}' if text in ('std::int64_t', 'double', 'bool') else ''
            lines.append(f'  {text} {member(f["name"], sname)}{init};')
        lines.append('};')
        return '\n'.join(lines)

    def method_fields(self, m):
        return [(f, *self.expr(f['types'], attach='attach://' in f['description'])) for f in m.get('fields', [])]

    def types_module(self):
        state = {}
        for t in self.types:
            self.visit(t, state)
        structs = [t for t in self.types if t not in self.unions or t in self.wrapped]
        out = [self.header(), 'export module cbot.tg.types;', 'import std;',
               'export import cbot.tg.input_file;  // input_file, chat_id_t',
               'export import cbot.boxed;  // optional Bot API objects', '',
               'export namespace cbot::tg {', '']
        out += [f'struct {snake(t)};' for t in structs]
        out.append('')
        for u in self.unions:
            if u in self.wrapped:
                continue
            doc = first_sentence(self.types[u].get('description'))
            out.append(f'// {doc}' if doc else '')
            out.append(f'using {snake(u)} = {self.variant_of(u)};')
        out.append('')
        for t in self.order:
            if t in self.wrapped:
                v = self.variant_of(t)
                out.append(f'// {first_sentence(self.types[t].get("description"))}')
                out.append(f'struct {snake(t)} : {v} {{\n  using variant::variant;\n}};')
            else:
                out.append(self.struct(t))
            out.append('')
        out.append('}  // namespace cbot::tg')
        return '\n'.join(out) + '\n'

    def methods_module(self):
        methods = self.spec['methods']
        type_names = {snake(t) for t in self.types}
        out = [self.header(), 'export module cbot.tg.methods;', 'import std;',
               'export import cbot.tg.types;', '', 'export namespace cbot::tg {', '']
        self.shortcuts = []  # (snake name, result type, has fields, all fields optional)
        for name, m in methods.items():
            sname = snake(name)
            if sname in type_names:
                sys.exit(f'method {name} collides with a type')
            if any(f['name'] in ('method', 'result_type') for f in m.get('fields', [])):
                sys.exit(f'method {name}: field name collides with a static member')
            result = self.expr(m['returns'])[0] if len(m['returns']) > 1 else self.one(m['returns'][0])[0]
            extra = [f'static constexpr std::string_view method = "{name}";', f'using result_type = {result};']
            self.types[name] = m  # struct() looks up descriptions by name
            out.append(self.struct(name, extra, method=m))
            del self.types[name]
            out.append('')
            all_optional = all(not f['required'] for f in m.get('fields', []))
            self.shortcuts.append((sname, result, bool(m.get('fields')), all_optional))
        out.append('}  // namespace cbot::tg')
        return '\n'.join(out) + '\n'

    # Short calls are plain member functions defined in methods.cpp: a bot module calling
    # api.send_message({...}) instantiates no JSON code and never handles a tg::message by value
    # (Message results come back as sent_message), which keeps its compile time in seconds.
    @staticmethod
    def returns(result):
        return 'sent_message' if result == 'tg::message' else result

    def api_methods_module(self):
        out = [self.header(), 'export module cbot.tg.api:methods;', 'import std;', 'import cbot.core;',
               'import cbot.tg.methods;', 'import :sent_message;', '', 'export namespace cbot::tg {', '',
               '// Every Bot API method as api.<method>({...}); methods returning a Message return sent_message.',
               'class api_methods {', ' public:']
        for sname, result, has_fields, all_optional in self.shortcuts:
            args = f'tg::{sname} p{" = {}" if all_optional else ""}' if has_fields else ''
            out.append(f'  task<{self.returns(result)}> {sname}({args});')
        out.append('\n  // Same as the short call, chosen by the params type (generic code: context::reply(P)).')
        for sname, result, has_fields, _ in self.shortcuts:
            if result == 'tg::message':
                out.append(f'  task<sent_message> send(tg::{sname} p);')
        out.append('\n protected:\n  api_methods() = default;\n};\n\n}  // namespace cbot::tg')
        return '\n'.join(out) + '\n'

    def methods_impl(self):
        out = [self.header(), 'module cbot.tg.api;', 'import std;', 'import cbot.core;', '',
               'namespace cbot::tg {', '']
        for sname, result, has_fields, _ in self.shortcuts:
            args = f'tg::{sname} p' if has_fields else ''
            arg = 'p' if has_fields else f'tg::{sname}{{}}'
            check = ''
            if sname == 'send_media_group':  # Telegram's limit, checked before anything is sent
                check = ('  if (p.media.size() < 2 || p.media.size() > 10)\n'
                         '    throw std::invalid_argument(std::format("sendMediaGroup: needs 2..10 items, got {}", '
                         'p.media.size()));\n')
            call = (f'static_cast<api&>(*this).send_impl({arg})' if result == 'tg::message'
                    else f'static_cast<api&>(*this)({arg})')
            out.append(f'task<{self.returns(result)}> api_methods::{sname}({args}) {{\n{check}  return {call};\n}}')
            if result == 'tg::message':
                out.append(f'task<sent_message> api_methods::send(tg::{sname} p) {{ return {sname}(std::move(p)); }}')
        out.append('\n}  // namespace cbot::tg')
        return '\n'.join(out) + '\n'

    def header(self):
        return (f'// Generated by tools/gen_botapi.py from the Bot API spec ({self.spec["version"]}, '
                f'{self.spec["release_date"]}). Do not edit.')


def main():
    src = sys.argv[1] if len(sys.argv) > 1 else SPEC_URL
    if src.startswith('http'):
        with urllib.request.urlopen(src) as r:
            spec = json.load(r)
    else:
        spec = json.loads(Path(src).read_text(encoding='utf-8'))
    g = Gen(spec)
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / 'types.cppm').write_text(g.types_module(), encoding='utf-8', newline='\n')
    (OUT / 'methods.cppm').write_text(g.methods_module(), encoding='utf-8', newline='\n')
    (OUT / 'api_methods.cppm').write_text(g.api_methods_module(), encoding='utf-8', newline='\n')
    (OUT / 'methods.cpp').write_text(g.methods_impl(), encoding='utf-8', newline='\n')
    print(f'{spec["version"]}: {len(g.types)} types ({len(g.indirect)} shared_ptr fields), '
          f'{len(spec["methods"])} methods -> {OUT}')
    for t, f in sorted(g.indirect):
        print(f'  shared_ptr: {t}.{f}')


if __name__ == '__main__':
    main()
