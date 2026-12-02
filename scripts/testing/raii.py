"""轻量C++词法边界检查，不证明资源配对或对象生命周期正确。

Task 5c-1：按资源族拆分规则与包装作用域（同族包装体内放行），支持 FILE_HANDLE 与 POSIX_FD；
词法器识别 `.`/`->`/`::`，成员方法调用（`cap_.open(...)`）与声明（`Type::open(...)`）不误报。
"""
import re

TOKEN = re.compile(r'//[^\n]*|/\*[\s\S]*?\*/|R"(?P<delimiter>[^ ()\\\t\r\n]{0,16})\([\s\S]*?\)(?P=delimiter)"|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|->|::|[A-Za-z_]\w*|[{};()]|[.]')
FAMILIES={
    'BARE_ANDROID_LOCK': ({'ANativeWindow_lock','ANativeWindow_unlockAndPost','AndroidBitmap_lockPixels','AndroidBitmap_unlockPixels'},
                          {'ScopedWindowLock','ScopedBitmapLock'}),
    'BARE_FILE_HANDLE': ({'fopen','fclose'}, {'ScopedFile'}),
    'BARE_POSIX_FD': ({'open','close','_open','_close'}, {'ScopedFd'}),
}
WRAPPER_FAMILY={wrapper:family for family,(_,wrappers) in FAMILIES.items() for wrapper in wrappers}
SYMBOL_FAMILY={symbol:family for family,(symbols,_) in FAMILIES.items() for symbol in symbols}
CALL_KEYWORDS={'return','else','do','throw'}


def _is_member_qualified(tokens,index,source,starts):
    """`.open` / `->open` / `Type::open` 不是裸调用；`std::fopen` 与裸 `::open` 仍按裸调用计。

    `::` 的判定看源码字符：其左侧（跳过空白）若是标识符结尾则是 `Type::name`；
    若是 `=`/`(`/`;` 等表达式字符则是全局 `::name`（token 流不含 `=`，不能只看 tokens）。"""
    if index<=0:
        return False
    prev=tokens[index-1]
    if prev in ('.','->'):
        return True
    if prev!='::':
        return False
    j=starts[index-1]-1
    while j>=0 and source[j] in ' \t\r\n':
        j-=1
    if j<0:
        return False
    ch=source[j]
    if not (ch.isalnum() or ch=='_'):
        return False
    k=j
    while k>=0 and (source[k].isalnum() or source[k]=='_'):
        k-=1
    owner=source[k+1:j+1]
    return owner!='std'


def _looks_like_declaration(tokens,index):
    """`Type name(` / `Type* name(` / `Type& name(` 形如声明而非调用。"""
    if index<=0:
        return False
    prev=tokens[index-1]
    if prev in ('*','&'):
        return True
    return bool(re.match(r'[A-Za-z_]\w*$',prev)) and prev not in CALL_KEYWORDS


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
            scopes.append(pending);pending=None
        elif token=='}':
            if scopes:scopes.pop()
        elif token in SYMBOL_FAMILY and index+1<len(tokens) and tokens[index+1]=='(':
            family=SYMBOL_FAMILY[token]
            if family in scopes:
                continue
            # 无参调用（`close();`）只可能是类内成员/自调用：POSIX open/close 与 fopen 都必须带参数。
            # 注意不能看 token 流（字符串/逗号会被词法过滤），必须看源码中 `(` 与下一个非空白字符。
            paren=starts[index+1]+1
            while paren<len(source) and source[paren] in ' \t\r\n':
                paren+=1
            if paren<len(source) and source[paren]==')':
                continue
            if _is_member_qualified(tokens,index,source,starts) or _looks_like_declaration(tokens,index):
                continue
            result.append(dict(line=source.count('\n',0,starts[index])+1,reason=family,symbol=token))
    if any(scopes):
        result.append(dict(line=source.count('\n')+1,reason='UNCLOSED_SCOPE'))
    return result
