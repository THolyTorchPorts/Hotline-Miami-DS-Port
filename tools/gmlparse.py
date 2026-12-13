"""GML (GMS 1.4) parser -> simple AST of tuples/dicts.

AST node forms (tuples, first element = kind):
  Statements:
    ('block', [stmts])
    ('var', [(name, expr_or_None)])
    ('globalvar', [names])
    ('if', cond, then, else_or_None)
    ('while', cond, body)
    ('do', body, cond)
    ('for', init, cond, step, body)
    ('repeat', count, body)
    ('switch', expr, [(case_expr_or_None, [stmts])])   # None == default
    ('with', expr, body)
    ('break',) ('continue',) ('exit',) ('return', expr_or_None)
    ('assign', op, lvalue, expr)          # op in = += -= *= /= |= &= ^= %=
    ('incdec', op, lvalue, prefix)        # as statement
    ('expr', expr)
  Expressions:
    ('num', float) ('str', s)
    ('id', name)                          # bare identifier
    ('dot', target_expr, name)            # target.name
    ('index', base_lvalue, [idx...], accessor)  # a[i] / a[i,j]; accessor None,'|','?','#','@'
    ('call', name, [args])
    ('bin', op, a, b)
    ('un', op, a)                         # '-', '!', '~', '+'
    ('incdec', op, lvalue, prefix)        # inside expression
    ('tern', c, a, b)
"""
from gmllex import lex, Tok

class ParseError(Exception):
    pass

ASSIGN_OPS = {'=', '+=', '-=', '*=', '/=', '|=', '&=', '^=', '%=', ':='}

# binary precedence (higher binds tighter)
BINPREC = {
    '||': 1, 'or': 1,
    '^^': 2, 'xor': 2,
    '&&': 3, 'and': 3,
    '<': 4, '<=': 4, '==': 4, '!=': 4, '<>': 4, '>': 4, '>=': 4, '=': 4,
    '|': 5, '&': 5, '^': 5,
    '<<': 6, '>>': 6,
    '+': 7, '-': 7,
    '*': 8, '/': 8, 'div': 8, 'mod': 8, '%': 8,
}
NORMOP = {'or': '||', 'and': '&&', 'xor': '^^', '=': '==', '<>': '!=', 'mod': '%'}

class Parser:
    def __init__(self, src, name='?'):
        self.toks = lex(src)
        self.i = 0
        self.name = name

    # --- token helpers
    def peek(self, k=0):
        return self.toks[min(self.i + k, len(self.toks) - 1)]

    def next(self):
        t = self.toks[self.i]
        if self.i < len(self.toks) - 1:
            self.i += 1
        return t

    def isop(self, v, k=0):
        t = self.peek(k)
        return t.t == 'op' and t.v == v

    def iskw(self, v, k=0):
        t = self.peek(k)
        return t.t == 'kw' and t.v == v

    def accept_op(self, v):
        if self.isop(v):
            self.next(); return True
        return False

    def accept_kw(self, v):
        if self.iskw(v):
            self.next(); return True
        return False

    def expect_op(self, v):
        t = self.next()
        if not (t.t == 'op' and t.v == v):
            raise ParseError('%s line %d: expected %r got %r' % (self.name, t.line, v, t))
        return t

    def skip_semis(self):
        while self.isop(';'):
            self.next()

    # --- program
    def parse_program(self):
        stmts = []
        self.skip_semis()
        while self.peek().t != 'eof':
            # stray closing braces at top level: skip (GM tolerates some garbage? be safe)
            if self.isop('}') or self.iskw('end'):
                self.next(); continue
            stmts.append(self.statement())
            self.skip_semis()
        return ('block', stmts)

    def block_until_close(self, closer_op='}', closer_kw='end'):
        stmts = []
        self.skip_semis()
        while True:
            t = self.peek()
            if t.t == 'eof':
                break
            if (t.t == 'op' and t.v == closer_op) or (t.t == 'kw' and t.v == closer_kw):
                self.next(); break
            stmts.append(self.statement())
            self.skip_semis()
        return ('block', stmts)

    def statement(self):
        t = self.peek()
        if t.t == 'op' and t.v == '{':
            self.next(); return self.block_until_close()
        if t.t == 'kw':
            v = t.v
            if v == 'begin':
                self.next(); return self.block_until_close()
            if v == 'var':
                self.next(); return self.var_decl()
            if v == 'globalvar':
                self.next()
                names = [self.next().v]
                while self.accept_op(','):
                    names.append(self.next().v)
                return ('globalvar', names)
            if v == 'if':
                self.next()
                cond = self.expression()
                self.accept_kw('then')
                self.skip_semis()
                then = self.statement()
                # allow ';' before else
                save = self.i
                self.skip_semis()
                if self.accept_kw('else'):
                    self.skip_semis()
                    els = self.statement()
                else:
                    self.i = save
                    els = None
                return ('if', cond, then, els)
            if v == 'while':
                self.next()
                cond = self.expression()
                self.accept_kw('do')
                self.skip_semis()
                return ('while', cond, self.statement())
            if v == 'do':
                self.next()
                body = self.statement()
                self.skip_semis()
                if not self.accept_kw('until'):
                    raise ParseError('%s: expected until' % self.name)
                cond = self.expression()
                return ('do', body, cond)
            if v == 'for':
                self.next()
                self.expect_op('(')
                init = None
                if not self.isop(';'):
                    init = self.simple_statement()
                self.expect_op(';')
                cond = None
                if not self.isop(';'):
                    cond = self.expression()
                self.expect_op(';')
                step = None
                if not self.isop(')'):
                    step = self.simple_statement()
                self.expect_op(')')
                self.skip_semis()
                return ('for', init, cond, step, self.statement())
            if v == 'repeat':
                self.next()
                cnt = self.expression()
                self.skip_semis()
                return ('repeat', cnt, self.statement())
            if v == 'switch':
                self.next()
                e = self.expression()
                self.skip_semis()
                opened_kw = False
                if not self.accept_op('{'):
                    if self.accept_kw('begin'):
                        opened_kw = True
                    else:
                        raise ParseError('%s: switch without {' % self.name)
                cases = []
                cur = None
                while True:
                    self.skip_semis()
                    t2 = self.peek()
                    if t2.t == 'eof':
                        break
                    if (t2.t == 'op' and t2.v == '}') or (t2.t == 'kw' and t2.v == 'end'):
                        self.next(); break
                    if self.accept_kw('case'):
                        ce = self.expression()
                        self.expect_op(':')
                        cur = (ce, [])
                        cases.append(cur)
                        continue
                    if self.accept_kw('default'):
                        self.expect_op(':')
                        cur = (None, [])
                        cases.append(cur)
                        continue
                    st = self.statement()
                    if cur is None:
                        cur = ('__pre__', [])
                        cases.append(cur)
                    cur[1].append(st)
                return ('switch', e, cases)
            if v == 'with':
                self.next()
                e = self.expression()
                self.accept_kw('do')
                self.skip_semis()
                return ('with', e, self.statement())
            if v == 'break':
                self.next(); return ('break',)
            if v == 'continue':
                self.next(); return ('continue',)
            if v == 'exit':
                self.next(); return ('exit',)
            if v == 'return':
                self.next()
                t2 = self.peek()
                if (t2.t == 'op' and t2.v in (';', '}')) or t2.t == 'eof' or (t2.t == 'kw' and t2.v in ('end', 'case', 'default')):
                    return ('return', None)
                return ('return', self.expression())
            if v == 'enum':
                raise ParseError('enum unsupported')
            if v in ('else', 'then', 'until', 'case', 'default', 'do'):
                # stray keyword: skip it
                self.next()
                return ('block', [])
        return self.simple_statement()

    def var_decl(self):
        decls = []
        while True:
            t = self.next()
            if t.t != 'id':
                raise ParseError('%s line %d: bad var decl %r' % (self.name, t.line, t))
            init = None
            if self.isop('=') or self.isop(':='):
                self.next()
                init = self.expression()
            decls.append((t.v, init))
            if not self.accept_op(','):
                break
        return ('var', decls)

    def simple_statement(self):
        """assignment, inc/dec, or call expression"""
        t = self.peek()
        if t.t == 'op' and t.v in ('++', '--'):
            self.next()
            lv = self.postfix(self.primary())
            return ('incdec', t.v, lv, True)
        if t.t == 'kw' and t.v == 'var':
            self.next(); return self.var_decl()
        e = self.postfix(self.primary())
        t = self.peek()
        if t.t == 'op' and t.v in ASSIGN_OPS:
            self.next()
            op = '=' if t.v == ':=' else t.v
            rhs = self.expression()
            return ('assign', op, e, rhs)
        if t.t == 'op' and t.v in ('++', '--'):
            self.next()
            return ('incdec', t.v, e, False)
        # expression statement (should be a call); allow binary continuation (rare)
        if e[0] != 'call':
            # e.g. "a == b" garbage; parse rest as expression for robustness
            e = self.binary_rest(e, 0)
        return ('expr', e)

    # --- expressions
    def expression(self):
        e = self.unary()
        e = self.binary_rest(e, 0)
        if self.isop('?'):
            self.next()
            a = self.expression()
            self.expect_op(':')
            b = self.expression()
            return ('tern', e, a, b)
        return e

    def binop_here(self):
        t = self.peek()
        if t.t == 'op' and t.v in BINPREC:
            return t.v
        if t.t == 'kw' and t.v in ('and', 'or', 'xor', 'div', 'mod'):
            return t.v
        return None

    def binary_rest(self, lhs, minprec):
        while True:
            op = self.binop_here()
            if op is None:
                return lhs
            prec = BINPREC[op]
            if prec < minprec:
                return lhs
            self.next()
            rhs = self.unary()
            while True:
                op2 = self.binop_here()
                if op2 is None or BINPREC[op2] <= prec:
                    break
                rhs = self.binary_rest(rhs, BINPREC[op2])
            lhs = ('bin', NORMOP.get(op, op), lhs, rhs)

    def unary(self):
        t = self.peek()
        if t.t == 'op' and t.v in ('-', '!', '~', '+'):
            self.next()
            a = self.unary()
            if t.v == '-' and a[0] == 'num':
                return ('num', -a[1])
            if t.v == '+':
                return a
            return ('un', t.v, a)
        if t.t == 'kw' and t.v == 'not':
            self.next()
            return ('un', '!', self.unary())
        if t.t == 'op' and t.v in ('++', '--'):
            self.next()
            lv = self.postfix(self.primary())
            return ('incdec', t.v, lv, True)
        e = self.postfix(self.primary())
        t = self.peek()
        if t.t == 'op' and t.v in ('++', '--'):
            # postfix inc in expression (only if lvalue)
            if e[0] in ('id', 'dot', 'index'):
                self.next()
                return ('incdec', t.v, e, False)
        return e

    def primary(self):
        t = self.next()
        if t.t == 'num':
            return ('num', t.v)
        if t.t == 'str':
            return ('str', t.v)
        if t.t == 'op' and t.v == '(':
            e = self.expression()
            self.expect_op(')')
            return ('paren', e)
        if t.t == 'id':
            if self.isop('('):
                self.next()
                args = []
                if not self.isop(')'):
                    args.append(self.expression())
                    while self.accept_op(','):
                        if self.isop(')'):
                            break
                        args.append(self.expression())
                self.expect_op(')')
                return ('call', t.v, args)
            return ('id', t.v)
        if t.t == 'kw' and t.v in ('and', 'or', 'xor', 'not', 'div', 'mod', 'begin', 'end'):
            raise ParseError('%s line %d: unexpected keyword %r' % (self.name, t.line, t.v))
        raise ParseError('%s line %d: unexpected token %r' % (self.name, t.line, t))

    def postfix(self, e):
        while True:
            t = self.peek()
            if t.t == 'op' and t.v == '.':
                self.next()
                n = self.next()
                if n.t not in ('id', 'kw'):
                    # e.g. "1." number artifacts
                    raise ParseError('%s line %d: bad member %r' % (self.name, n.line, n))
                inner = e[1] if e[0] == 'paren' else e
                e = ('dot', inner, n.v)
                continue
            if t.t == 'op' and t.v in ('[', '[|', '[?', '[#', '[@'):
                self.next()
                acc = None if t.v == '[' else t.v[1]
                idx = [self.expression()]
                while self.accept_op(','):
                    idx.append(self.expression())
                self.expect_op(']')
                e = ('index', e, idx, acc)
                continue
            if e[0] == 'paren':
                return e[1]
            return e


def parse(src, name='?'):
    return Parser(src, name).parse_program()


if __name__ == '__main__':
    import sys, pickle, traceback
    sys.path.insert(0, '.')
    from gmxload import Project
    p = pickle.load(open('../build/project.pkl', 'rb'))
    bad = 0; total = 0
    def tryp(src, name):
        global bad, total
        total += 1
        try:
            parse(src, name)
        except Exception as ex:
            bad += 1
            if bad < 40:
                print('ERR', name, ex)
    for n, s in p.scripts.items():
        tryp(s, 'script ' + n)
    for o in p.objects.values():
        for e in o['events']:
            for a in e['actions']:
                if a['id'] == '603':
                    tryp(a['args'][0][1], '%s ev%d_%s' % (o['name'], e['type'], e['num']))
    for r in p.rooms.values():
        tryp(r['code'], 'room ' + r['name'])
        for i in r['instances']:
            if i.get('code'):
                tryp(i['code'], 'inst %s %s' % (r['name'], i['name']))
    print('parsed', total, 'errors', bad)
