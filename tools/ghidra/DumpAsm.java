//@category SF2000
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.address.AddressSet;
import ghidra.program.model.listing.Instruction;
import ghidra.program.model.listing.Listing;
import ghidra.program.model.mem.Memory;
import java.io.FileWriter;
import java.io.PrintWriter;

public class DumpAsm extends GhidraScript {
    @Override
    public void run() throws Exception {
        PrintWriter out = new PrintWriter(new FileWriter("/home/evan/Projects/SF2000/ghidra_asm.txt"));
        Listing listing = currentProgram.getListing();
        Memory mem = currentProgram.getMemory();
        long[] targets = {0xa10229ecL, 0xa1022cf0L, 0xa1022e90L, 0xa1022ba8L, 0xa1022e74L, 0xa1022ed8L, 0xa1022ef4L};
        for (long t : targets) {
            out.println("==================================================");
            out.println("CODE AROUND " + Long.toHexString(t));
            Address start = currentProgram.getAddressFactory().getDefaultAddressSpace().getAddress(t - 0x300);
            Address end   = currentProgram.getAddressFactory().getDefaultAddressSpace().getAddress(t + 0x80);
            Instruction inst = listing.getInstructionAt(start);
            while (inst != null && inst.getAddress().compareTo(end) < 0) {
                out.println(inst.getAddress() + "  " + inst);
                inst = inst.getNext();
            }
        }
        out.close();
        println("asm dump complete");
    }
}
