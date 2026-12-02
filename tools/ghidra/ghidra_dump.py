# @category SF2000
# Dump xrefs + decompilation for key bootloader strings
from ghidra.app.decompiler import DecompInterface

out = open('/home/evan/Projects/SF2000/ghidra_findings.txt', 'w')

def log(msg):
    out.write(msg + '\n')
    out.flush()

prog = currentProgram
fm = prog.getFunctionManager()
mem = prog.getMemory()

key = [
    b"Run Maincode",
    b"main_entry",
    b"CRC error",
    b"magic number error",
    b"Reading upgrade file",
    b"Read FW cost",
    b"bootloader cost",
    b"correct:0x%x",
    b"calculate:0x%x",
    b"Please burn firmware",
    b"Run Maincode, main_entry",
]

def find_ascii(text):
    return mem.findBytes(prog.getMinAddress(), text, None, True, monitor)

def decompile(fn):
    if fn is None:
        return "(no function)"
    dec = DecompInterface()
    dec.openProgram(prog)
    res = dec.decompileFunction(fn, 60, monitor)
    if res is not None and res.decompileCompleted():
        return res.getDecompiledFunction().getC()
    return "(decompile failed)"

for text in key:
    log("=" * 70)
    log("STRING: %r" % text)
    addr = find_ascii(text)
    if addr is None:
        log("  (not found)")
        continue
    log("  at %s" % addr)
    refs = getReferencesTo(addr)
    seen = set()
    cnt = 0
    for r in refs:
        frm = r.getFromAddress()
        fn = fm.getFunctionContaining(frm)
        if fn is None:
            log("  xref from %s (no function)" % frm)
            continue
        entry = fn.getEntryPoint()
        if entry in seen:
            continue
        seen.add(entry)
        cnt += 1
        log("  xref from %s  func=%s @ %s" % (frm, fn.getName(), entry))
        log("  ---- decompile %s ----" % fn.getName())
        log(decompile(fn))
        log("  ---- end ----")
    if cnt == 0:
        log("  (no xrefs)")

out.close()
print("dump complete")
