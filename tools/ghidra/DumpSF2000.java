//@category SF2000
// Dump xrefs + decompilation for key bootloader strings
import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.DecompInterface;
import ghidra.app.decompiler.DecompileResults;
import ghidra.program.model.listing.Function;
import ghidra.program.model.listing.FunctionManager;
import ghidra.program.model.mem.Memory;
import ghidra.program.model.symbol.Reference;
import ghidra.program.model.address.Address;
import java.io.FileWriter;
import java.io.PrintWriter;
import java.util.HashSet;

public class DumpSF2000 extends GhidraScript {
    @Override
    public void run() throws Exception {
        PrintWriter out = new PrintWriter(new FileWriter("/home/evan/Projects/SF2000/ghidra_findings.txt"));
        FunctionManager fm = currentProgram.getFunctionManager();
        Memory mem = currentProgram.getMemory();
        DecompInterface dec = new DecompInterface();
        dec.openProgram(currentProgram);

        String[] keys = {
            "%sRun Maincode",
            "%sCRC error",
            "%smagic number error",
            "%sReading upgrade file",
            "%sRead FW cost",
            "%sbootloader cost",
            "%sPlease burn firmware",
            "%sRun Maincode, main_entry"
        };

        for (String key : keys) {
            out.println("==================================================");
            out.println("STRING: \"" + key + "\"");
            byte[] pat = key.getBytes();
            Address addr = mem.findBytes(currentProgram.getMinAddress(), pat, null, true, monitor);
            if (addr == null) {
                out.println("  (not found)");
                continue;
            }
            out.println("  at " + addr);
            Reference[] refs = getReferencesTo(addr);
            HashSet<Address> seen = new HashSet<Address>();
            int cnt = 0;
            for (Reference r : refs) {
                Address from = r.getFromAddress();
                Function fn = fm.getFunctionContaining(from);
                if (fn == null) {
                    out.println("  xref from " + from + " (no function)");
                    continue;
                }
                Address entry = fn.getEntryPoint();
                if (seen.contains(entry)) continue;
                seen.add(entry);
                cnt++;
                out.println("  xref from " + from + "  func=" + fn.getName() + " @ " + entry);
                out.println("  ---- decompile " + fn.getName() + " ----");
                DecompileResults res = dec.decompileFunction(fn, 60, monitor);
                if (res != null && res.decompileCompleted()) {
                    out.println(res.getDecompiledFunction().getC());
                } else {
                    out.println("  (decompile failed)");
                }
                out.println("  ---- end ----");
            }
            if (cnt == 0) out.println("  (no xrefs)");
        }
        out.close();
        println("dump complete");
    }
}
