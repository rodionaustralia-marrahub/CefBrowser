# Poor man's crash triage (no debugger on this machine): reads a Windows minidump, takes the
# faulting thread's stack and prints every value that points into one of our modules, resolved
# with the linker .map file.   python -I tools/dump-stack.py <dump> <CefBrowser.map> [module]
import bisect
import re
import struct
import sys


def main():
    dump = open(sys.argv[1], 'rb').read()
    map_path = sys.argv[2]
    want = (sys.argv[3] if len(sys.argv) > 3 else 'CefBrowser.dll').lower()
    sig, _ver, nstreams, dir_rva = struct.unpack_from('<IIII', dump, 0)
    assert sig == 0x504D444D, 'not a minidump'
    streams = {}
    for i in range(nstreams):
        stype, size, rva = struct.unpack_from('<III', dump, dir_rva + i * 12)
        streams[stype] = (size, rva)

    modules = []
    _, rva = streams[4]
    (count,) = struct.unpack_from('<I', dump, rva)
    for i in range(count):
        off = rva + 4 + i * 108
        base, size, _chk, _ts, name_rva = struct.unpack_from('<QIIII', dump, off)
        (nlen,) = struct.unpack_from('<I', dump, name_rva)
        name = dump[name_rva + 4:name_rva + 4 + nlen].decode('utf-16le')
        modules.append((base, size, name.split('\\')[-1]))

    def module_of(addr):
        for base, size, name in modules:
            if base <= addr < base + size:
                return name, addr - base
        return None, 0

    if 6 not in streams:
        return all_threads(dump, streams, modules, module_of, map_path, want)
    _, rva = streams[6]
    thread_id = struct.unpack_from('<I', dump, rva)[0]
    code, _flags, _rec, address = struct.unpack_from('<IIQQ', dump, rva + 8)
    ctx_size, ctx_rva = struct.unpack_from('<II', dump, rva + 8 + 152)
    rsp = struct.unpack_from('<Q', dump, ctx_rva + 0x98)[0]
    rip = struct.unpack_from('<Q', dump, ctx_rva + 0xF8)[0]
    print('exception %08x at %x  (%s+%x)  thread %d' % ((code, address) + module_of(address) + (thread_id,)))
    print('rip %s+%x' % module_of(rip))

    syms = []
    for line in open(map_path, encoding='utf-8', errors='replace'):
        m = re.match(r'\s*[0-9a-f]{4}:[0-9a-f]{8}\s+(\S+)\s+([0-9a-f]{16})\s+f', line)
        if m:
            syms.append((int(m.group(2), 16) - 0x180000000, m.group(1)))
    syms.sort()
    keys = [s[0] for s in syms]

    def sym(rva_):
        i = bisect.bisect_right(keys, rva_) - 1
        return '%s+%x' % (syms[i][1], rva_ - syms[i][0]) if i >= 0 else '?'

    # Optional: resolve libcef.dll addresses with the official release symbols through dbghelp.
    cef_sym = None
    if len(sys.argv) > 5:
        import ctypes
        from ctypes import wintypes

        class SYMBOL_INFOW(ctypes.Structure):
            _fields_ = [('SizeOfStruct', wintypes.ULONG), ('TypeIndex', wintypes.ULONG), ('Reserved', ctypes.c_uint64 * 2),
                        ('Index', wintypes.ULONG), ('Size', wintypes.ULONG), ('ModBase', ctypes.c_uint64), ('Flags', wintypes.ULONG),
                        ('Value', ctypes.c_uint64), ('Address', ctypes.c_uint64), ('Register', wintypes.ULONG), ('Scope', wintypes.ULONG),
                        ('Tag', wintypes.ULONG), ('NameLen', wintypes.ULONG), ('MaxNameLen', wintypes.ULONG), ('Name', ctypes.c_wchar * 1024)]

        dbg = ctypes.WinDLL('dbghelp')
        hproc = ctypes.c_void_p(0xC0FFEE)
        dbg.SymSetOptions(0x2 | 0x10)
        dbg.SymInitializeW(hproc, ctypes.c_wchar_p(sys.argv[4]), False)
        dbg.SymLoadModuleExW.restype = ctypes.c_uint64
        dbg.SymLoadModuleExW.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_wchar_p, ctypes.c_wchar_p, ctypes.c_uint64, wintypes.DWORD,
                                         ctypes.c_void_p, wintypes.DWORD]
        dbg.SymFromAddrW.argtypes = [ctypes.c_void_p, ctypes.c_uint64, ctypes.POINTER(ctypes.c_uint64), ctypes.POINTER(SYMBOL_INFOW)]
        cef_base = [m for m in modules if m[2].lower() == 'libcef.dll'][0]
        loaded = dbg.SymLoadModuleExW(hproc, None, sys.argv[5], None, cef_base[0], cef_base[1], None, 0)

        def cef_sym(addr):
            info = SYMBOL_INFOW()
            info.SizeOfStruct = 88
            info.MaxNameLen = 1000
            disp = ctypes.c_uint64(0)
            if loaded and dbg.SymFromAddrW(hproc, addr, ctypes.byref(disp), ctypes.byref(info)):
                return '%s+%x' % (info.Name, disp.value)
            return None

        print('rip ->', cef_sym(rip))

    _, rva = streams[3]
    (count,) = struct.unpack_from('<I', dump, rva)
    for i in range(count):
        off = rva + 4 + i * 48
        tid = struct.unpack_from('<I', dump, off)[0]
        if tid != thread_id:
            continue
        start, size, mem_rva = struct.unpack_from('<QII', dump, off + 24)
        stack = dump[mem_rva:mem_rva + size]
        first = max(0, rsp - start)
        shown = 0
        for p in range(first - first % 8, len(stack) - 7, 8):
            (val,) = struct.unpack_from('<Q', stack, p)
            name, mrva = module_of(val)
            if not name:
                continue
            if name.lower() == want:
                print('  %s  %s' % (name, sym(mrva)))
                shown += 1
            elif shown < 40 and name.lower() == 'libcef.dll':
                s = cef_sym(val) if cef_sym else None
                if cef_sym is None or s:
                    print('  libcef.dll+%x  %s' % (mrva, s or ''))
            if shown >= 25:
                break


def all_threads(dump, streams, modules, module_of, map_path, want):
    """Live-process dump (no exception): print our frames for every thread that has any."""
    syms = []
    for line in open(map_path, encoding='utf-8', errors='replace'):
        m = re.match(r'\s*[0-9a-f]{4}:[0-9a-f]{8}\s+(\S+)\s+([0-9a-f]{16})\s+f', line)
        if m:
            syms.append((int(m.group(2), 16) - 0x180000000, m.group(1)))
    syms.sort()
    keys = [s[0] for s in syms]
    mem64 = None
    if 9 in streams:  # full dump: stacks live in the Memory64 list
        _, r9 = streams[9]
        n, base_rva = struct.unpack_from('<QQ', dump, r9)
        mem64 = []
        off = base_rva
        for i in range(n):
            start, size = struct.unpack_from('<QQ', dump, r9 + 16 + i * 16)
            mem64.append((start, size, off))
            off += size
    def read(addr, size):
        if mem64:
            for start, sz, off in mem64:
                if start <= addr < start + sz:
                    return dump[off + (addr - start): off + (addr - start) + min(size, start + sz - addr)]
        return b''
    _, rva = streams[3]
    (count,) = struct.unpack_from('<I', dump, rva)
    for i in range(count):
        off = rva + 4 + i * 48
        tid = struct.unpack_from('<I', dump, off)[0]
        start, size, mem_rva = struct.unpack_from('<QII', dump, off + 24)
        ctx_size, ctx_rva = struct.unpack_from('<II', dump, off + 40)
        rsp = struct.unpack_from('<Q', dump, ctx_rva + 0x98)[0]
        stack = dump[mem_rva:mem_rva + size] if mem_rva else read(rsp, 16384)
        base = start if mem_rva else rsp
        frames = []
        for p in range(max(0, rsp - base) & ~7, len(stack) - 7, 8):
            (val,) = struct.unpack_from('<Q', stack, p)
            name, mrva = module_of(val)
            if name and name.lower() == want:
                k = bisect.bisect_right(keys, mrva) - 1
                frames.append('%s+%x' % (syms[k][1], mrva - syms[k][0]) if k >= 0 else hex(mrva))
            elif name and name.lower() in ('ntdll.dll', 'kernelbase.dll') and len(frames) == 0 and p < (max(0, rsp - base) & ~7) + 64:
                frames.append('[%s+%x]' % (name, mrva))
        ours = [f for f in frames if not f.startswith('[')]
        if ours:
            print('thread %d:' % tid)
            for f in frames[:14]:
                print('   ', f)


main()