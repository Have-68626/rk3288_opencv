"""轻量C++词法边界检查，不证明资源配对或对象生命周期正确。

Task 5c-1/5c-2：按资源族拆分规则与包装作用域（同族包装体内放行），覆盖 ANDROID_LOCK、
FILE_HANDLE、POSIX_FD 与 SOCKET_HANDLE；词法器识别 `.`/`->`/`::`，成员方法调用与声明不误报。
包装作用域有两类：同族包装类（`ScopedFile`/`ScopedFd`/`SocketGuard`…）与包装函数
（`closeSocket` 的实现体内允许调用其底层 `closesocket`/`::close`）。
"""
import re

TOKEN = re.compile(r'//[^\n]*|/\*[\s\S]*?\*/|R"(?P<delimiter>[^ ()\\\t\r\n]{0,16})\([\s\S]*?\)(?P=delimiter)"|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|->|::|[A-Za-z_]\w*|[{};()]|[.]')
FAMILIES={
    'BARE_ANDROID_LOCK': ({'ANativeWindow_lock','ANativeWindow_unlockAndPost','AndroidBitmap_lockPixels','AndroidBitmap_unlockPixels'},
                          {'ScopedWindowLock','ScopedBitmapLock'}),
    'BARE_FILE_HANDLE': ({'fopen','fclose'}, {'ScopedFile'}),
    'BARE_POSIX_FD': ({'open','close','_open','_close'}, {'ScopedFd'}),
    'BARE_SOCKET_HANDLE': ({'socket','closesocket','closeSocket'}, {'SocketGuard'}),
}
WRAPPER_FAMILY={wrapper:family for family,(_,wrappers) in FAMILIES.items() for wrapper in wrappers}
SYMBOL_FAMILY={symbol:family for family,(symbols,_) in FAMILIES.items() for symbol in symbols}
# 包装函数的实现体内允许调用其底层原语；closeSocket 在两个平台分别落到 closesocket 与 ::close。
FUNCTION_WRAPPER_FAMILIES={'closeSocket': {'BARE_SOCKET_HANDLE','BARE_POSIX_FD'}}
CALL_KEYWORDS={'return','else','do','throw'}
TYPE_KEYWORDS={'void','bool','int','char','short','long','float','double','unsigned','signed',
               'size_t','ssize_t','auto','const','static','inline','virtual','explicit'}


def _qualified_chain_start(tokens,index):
    """从 `::` 前的 owner 向前回溯到 `a::b::c` 链的首个标识符下标；不是标识符链返回 None。"""
    if index<2:
        return None
    j=index-2
    if not re.match(r'[A-Za-z_]\w*$',tokens[j]):
        return None
    while j>=2 and tokens[j-1]=='::' and re.match(r'[A-Za-z_]\w*$',tokens[j-2]):
        j-=2
    return j


def _is_member_qualified(tokens,index,source,starts):
    """`.open` / `->open` 不是裸调用；`Type::open(...)` 定义与包装类工厂也不是裸调用。

    `std::fopen` 与全局 `::open` 仍按裸调用计。命名空间限定调用（如
    `rk_win::net::closeSocket(s)`）必须与 `void MppDecoder::open(...)` 的定义形态区分：
    看限定链左侧 token —— `return`/语句边界/`=` 赋值是调用，返回类型/类型名是定义。"""
    if index<=0:
        return False
    prev=tokens[index-1]
    if prev in ('.','->'):
        return True
    if prev!='::':
        return False
    # 全局 `::name`：`::` 左侧（跳过空白）不是标识符结尾。
    j=starts[index-1]-1
    while j>=0 and source[j] in ' \t\r\n':
        j-=1
    if j<0 or not (source[j].isalnum() or source[j]=='_'):
        return False
    start=_qualified_chain_start(tokens,index)
    if start is None:
        return False  # 全局 `::open`
    if tokens[index-2] in WRAPPER_FAMILY:
        return True   # rk_core::ScopedFd::open / SocketGuard::createTcp 等工厂
    if tokens[start] in WRAPPER_FAMILY:
        return True   # SocketGuard::createTcp / ScopedFd::open 等工厂
    if tokens[start]=='std':
        return False
    if start==0:
        return False  # 语句开头的 `ns::func(...)` 是调用
    left=tokens[start-1]
    if left in CALL_KEYWORDS:
        return False
    if left in ('*','&') or left in TYPE_KEYWORDS:
        return True   # 返回类型 + `Type::name(` 定义
    if re.match(r'[A-Za-z_]\w*$',left):
        # `auto x = Foo::bar()`：token 流不含 `=`，看源码 gap。
        gap=source[starts[start-1]+len(left):starts[start]]
        return '=' not in gap
    return False


def _looks_like_declaration(tokens,index,source,starts):
    """`Type name(` / `Type* name(` / `Type& name(` 形如声明而非调用。

    token 流不含 `=`/`,`/`(`，故还需看源码：若 `name` 左侧是表达式字符（`=`/`(`/`,`/`;`…），
    `auto x = closeSocket(...)` 或 `foo(bar, close(fd))` 这类写法必须按调用处理。"""
    if index<=0:
        return False
    prev=tokens[index-1]
    if prev in ('*','&'):
        return True
    if not re.match(r'[A-Za-z_]\w*$',prev) or prev in CALL_KEYWORDS:
        return False
    if prev in TYPE_KEYWORDS:
        return True
    # token 流不含 `=`/`,`/`(`：prev 与 symbol 之间的原文若出现这些字符，是表达式而非声明。
    gap=source[starts[index-1]+len(prev):starts[index]]
    if '=' in gap or ',' in gap or '(' in gap or '?' in gap:
        return False
    left=starts[index-1]-1
    while left>=0 and source[left] in ' \t\r\n':
        left-=1
    if left>=0 and source[left] in '=,![&|+*/<>()':
        return False
    return True


def _enclosing_call_name(tokens,index):
    """`{` 之前的函数/方法名（跳过 const/noexcept 等限定符）；识别不出返回 None。"""
    j=index-1
    while j>=0 and tokens[j] in ('const','noexcept','override','final'):
        j-=1
    if j<0 or tokens[j]!=')':
        return None
    depth=0
    while j>=0:
        if tokens[j]==')':
            depth+=1
        elif tokens[j]=='(':
            depth-=1
            if depth==0:
                break
        j-=1
    if j<=0:
        return None
    name=tokens[j-1]
    return name if re.match(r'[A-Za-z_]\w*$',name) else None


def scan(source):
    matches=[m for m in TOKEN.finditer(source) if not (m.group().startswith(('//','/*','R"','"',"'")))]
    tokens=[m.group() for m in matches]
    starts=[m.start() for m in matches]
    scopes=[];pending=None;result=[]
    for index,token in enumerate(tokens):
        if token in ('class','struct') and index+1<len(tokens):
            pending=WRAPPER_FAMILY.get(tokens[index+1])
        elif token==';':
            pending=None
        elif token=='{':
            families=None
            if pending:
                families={pending}
            else:
                name=_enclosing_call_name(tokens,index)
                if name in FUNCTION_WRAPPER_FAMILIES:
                    families=set(FUNCTION_WRAPPER_FAMILIES[name])
            scopes.append(families);pending=None
        elif token=='}':
            if scopes:scopes.pop()
        elif token in SYMBOL_FAMILY and index+1<len(tokens) and tokens[index+1]=='(':
            family=SYMBOL_FAMILY[token]
            if any(scope and family in scope for scope in scopes):
                continue
            # 无参调用（`close();`）只可能是类内成员/自调用：这些 POSIX/CRT 原语都必须带参数。
            # 注意不能看 token 流（字符串/逗号会被词法过滤），必须看源码中 `(` 与下一个非空白字符。
            paren=starts[index+1]+1
            while paren<len(source) and source[paren] in ' \t\r\n':
                paren+=1
            if paren<len(source) and source[paren]==')':
                continue
            if _is_member_qualified(tokens,index,source,starts) or _looks_like_declaration(tokens,index,source,starts):
                continue
            result.append(dict(line=source.count('\n',0,starts[index])+1,reason=family,symbol=token))
    if any(scopes):
        result.append(dict(line=source.count('\n')+1,reason='UNCLOSED_SCOPE'))
    return result
