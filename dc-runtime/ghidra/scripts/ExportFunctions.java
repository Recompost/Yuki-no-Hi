// Export every function (entry, size, name, callers) to a CSV for the recompiler.
// Usage (headless): -postScript ExportFunctions.java <out.csv>
// @category illbleed
import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.Function;
import ghidra.program.model.listing.FunctionIterator;

import java.io.PrintWriter;

public class ExportFunctions extends GhidraScript {
    @Override
    protected void run() throws Exception {
        String[] args = getScriptArgs();
        String out = args.length > 0 ? args[0] : "functions.csv";
        int n = 0;
        try (PrintWriter w = new PrintWriter(out, "UTF-8")) {
            w.println("start,end,size,name,callers");
            FunctionIterator it = currentProgram.getFunctionManager().getFunctions(true);
            while (it.hasNext()) {
                Function f = it.next();
                long start = f.getEntryPoint().getOffset();
                long end = f.getBody().getMaxAddress().getOffset() + 1;
                int callers = f.getCallingFunctions(monitor).size();
                w.printf("0x%08x,0x%08x,%d,%s,%d%n", start, end, end - start, f.getName(), callers);
                n++;
            }
        }
        println("Exported " + n + " functions to " + out);
    }
}
