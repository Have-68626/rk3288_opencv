"""4 个词法符号族（Android 锁、fopen/fclose、open/close、socket/closesocket/closeSocket）；
只做词法边界检查，不冒充 C++ 语义或全族生命周期验证。"""
from pathlib import Path
import sys
import pytest
sys.path.insert(0,str(Path(__file__).resolve().parents[2]/'scripts'))


@pytest.mark.parametrize('source',[
    'class ScopedWindowLock { void f(){ ANativeWindow_lock(w,b,0); } }; ANativeWindow_lock(w,b,0);',
    'class ScopedWindowLock { void f(){ ANativeWindow_lock(w,b,0); } }; void g(){ ANativeWindow_lock(w,b,0); }',
    'struct ScopedBitmapLock; void g(){ AndroidBitmap_unlockPixels(e,b); }',
    'void g(){ AndroidBitmap_lockPixels(e,b,p); }',
])
def test_outside_wrapper_calls_are_detected_even_on_same_line(source):
    from testing.raii import scan
    assert len(scan(source))==1


@pytest.mark.parametrize('source',[
    'class ScopedWindowLock { void f(){ ANativeWindow_lock(w,b,0); ANativeWindow_unlockAndPost(w); } };',
    'const char* a=R"tag(\n{{ ANativeWindow_lock(w,b,0);\n)tag";',
    '// ANativeWindow_lock(w,b,0);\n/* AndroidBitmap_lockPixels(e,b,p); */',
    'const char* s="AndroidBitmap_unlockPixels(e,b);";',
])
def test_comments_strings_and_wrapper_body_are_not_false_positives(source):
    from testing.raii import scan
    assert scan(source)==[]


def test_unclosed_wrapper_is_visible_instead_of_silent_exemption():
    from testing.raii import scan
    assert scan('class ScopedWindowLock { void f(){ ANativeWindow_lock(w,b,0); }')[0]['reason']=='UNCLOSED_SCOPE'


# Task 5c-1：文件句柄与 POSIX fd 族；成员方法/声明不误报，裸调用必报，同族包装体放行。
def test_member_calls_are_not_bare():
    from testing.raii import scan
    src='void g(){ cap_.open(dev); obj->close(); file.open("x"); events.open(dir,1,2); }'
    assert scan(src)==[]


def test_bare_file_handle_and_posix_fd_are_reported():
    from testing.raii import scan
    src='void g(){ std::fopen("a","r"); std::fclose(f); int fd = ::open("/x",0); close(fd); }'
    assert sorted(x['reason'] for x in scan(src))==[
        'BARE_FILE_HANDLE','BARE_FILE_HANDLE','BARE_POSIX_FD','BARE_POSIX_FD']


def test_wrappers_allow_same_family_only():
    from testing.raii import scan
    src='class ScopedFile { void f(){ std::fopen("a","r"); std::fclose(p); } }; void g(){ std::fopen("a","r"); }'
    r=scan(src)
    assert len(r)==1 and r[0]['reason']=='BARE_FILE_HANDLE'
    src2='class ScopedFd { void f(){ int fd=::open("x",0); ::close(fd); } }; void g(){ int fd=::open("x",0); }'
    r2=scan(src2)
    assert len(r2)==1 and r2[0]['reason']=='BARE_POSIX_FD'


def test_cross_family_wrapper_does_not_exempt():
    from testing.raii import scan
    assert len(scan('class ScopedFd { void f(){ std::fopen("a","r"); } };'))==1


def test_declarations_and_qualified_definitions_are_not_calls():
    from testing.raii import scan
    src='class A { CameraOpenResult open(int w); }; bool MppDecoder::open(const std::string& p){ return true; }'
    assert scan(src)==[]


# Task 5c-2：SOCKET_HANDLE 族；SocketGuard 工厂体内放行，裸 socket/closesocket/closeSocket 必报，
# closeSocket 包装函数实现体内的底层调用豁免。
def test_socket_family():
    from testing.raii import scan
    src=('struct SocketGuard { SOCKET s; static SocketGuard createTcp()'
         '{ return SocketGuard(socket(1,2,3)); } };'
         ' void g(){ closesocket(s); auto x = closeSocket(s); }')
    assert sorted(x['reason'] for x in scan(src))==['BARE_SOCKET_HANDLE','BARE_SOCKET_HANDLE']


def test_closeSocket_wrapper_function_body_is_exempt():
    from testing.raii import scan
    src='void closeSocket(Socket s){ closesocket(s); } void g(){ closeSocket(x); }'
    r=scan(src)
    assert len(r)==1 and r[0]['reason']=='BARE_SOCKET_HANDLE'


# Task 5c 复审：命名空间限定调用与实参位置调用的漏报回归。
def test_namespace_qualified_bare_call_reported():
    from testing.raii import scan
    r=scan('void g(){ rk_win::net::closeSocket(s); }')
    assert len(r)==1 and r[0]['reason']=='BARE_SOCKET_HANDLE'


def test_qualified_definitions_and_factories_exempt():
    from testing.raii import scan
    src=('void MppDecoder::open(int fd); '
         'void g(){ return SocketGuard::createTcp(); }')
    assert scan(src)==[]


def test_assignment_qualified_call_reported():
    from testing.raii import scan
    r=scan('void g(){ auto x = A::open(fd); }')
    assert len(r)==1 and r[0]['reason']=='BARE_POSIX_FD'


def test_argument_position_calls_reported():
    from testing.raii import scan
    src='void f(){ foo(bar, close(fd)); foo2(close(fd)); }'
    assert sorted(x['reason'] for x in scan(src))==['BARE_POSIX_FD','BARE_POSIX_FD']


@pytest.mark.parametrize('source',[
    'void f(){ foo(bar, rk_win::net::closeSocket(s)); }',
    'void f(){ a && close(fd); }',
    'void f(){ return a ? b : close(fd); }',
    'void f(){ std::cout << close(fd); }',
    'void f(){ a ? b : rk_win::net::closeSocket(s); }',
])
def test_bare_calls_in_arguments_ternary_logical_and_stream_are_detected(source):
    from testing.raii import scan
    assert len(scan(source))==1


@pytest.mark.parametrize('source',[
    'void* Foo::open(const char* p);',
    'int& closeSocket(int fd);',
    'static inline void* my_open(int x) { return nullptr; }',
])
def test_declaration_gap_whitelist_does_not_false_positive(source):
    from testing.raii import scan
    assert scan(source)==[]
