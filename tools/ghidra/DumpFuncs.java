//@category SF2000
import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.DecompInterface;
import ghidra.app.decompiler.DecompileResults;
import ghidra.program.model.listing.Function;
import ghidra.program.model.listing.FunctionManager;
import ghidra.program.model.address.Address;
import java.io.FileWriter;
import java.io.PrintWriter;

public class DumpFuncs extends GhidraScript {
    @Override
    public void run() throws Exception {
        PrintWriter out = new PrintWriter(new FileWriter("/home/evan/Projects/SF2000/ghidra_funcs.txt"));
        FunctionManager fm = currentProgram.getFunctionManager();
        DecompInterface dec = new DecompInterface();
        dec.openProgram(currentProgram);
        long[] addrs = {0x810037ecL, 0x81003838L, 0x81003d14L, 0x810031d4L,
                        0x8100394cL, 0x81003ce0L, 0x81003658L, 0x81003d68L,
                        0x81003320L, 0x81004014L, 0x81019888L};
        for (long a : addrs) {
            Address addr = currentProgram.getAddressFactory().getDefaultAddressSpace().getAddress(a);
            Function fn = fm.getFunctionAt(addr);
            out.println("==================================================");
            if (fn == null) {
                out.println("NO FUNCTION at " + addr);
                continue;
            }
            out.println("FUNCTION " + fn.getName() + " @ " + addr);
            DecompileResults res = dec.decompileFunction(fn, 60, monitor);
            if (res != null && res.decompileCompleted()) {
                out.println(res.getDecompiledFunction().getC());
            } else {
                out.println("(decompile failed)");
            }
        }
        out.close();
        println("funcs dump complete");
    }
}
