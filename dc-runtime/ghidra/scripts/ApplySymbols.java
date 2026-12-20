// Apply names from analysis/local/sdk_symbols.csv (tools/sigmatch.py output, local only).
// Signature matches become functions; xref-propagated names become labels
// (functions if the address already holds code).
// Usage (headless): -postScript ApplySymbols.java <sdk_symbols.csv>
// @category illbleed
import ghidra.app.cmd.disassemble.DisassembleCommand;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import ghidra.program.model.symbol.SourceType;

import java.nio.file.Files;
import java.nio.file.Paths;
import java.util.List;

public class ApplySymbols extends GhidraScript {
    @Override
    protected void run() throws Exception {
        String path = getScriptArgs()[0];
        List<String> lines = Files.readAllLines(Paths.get(path));
        int funcs = 0, labels = 0, renamed = 0;
        for (String line : lines.subList(1, lines.size())) {
            String[] c = line.split(",", -1);
            Address a = toAddr(Long.parseLong(c[0].substring(2), 16));
            String name = c[1];
            boolean sig = c[5].startsWith("sig");
            Function f = getFunctionAt(a);
            if (f == null && sig) {
                // a previous mis-analysis may have swallowed this address
                Function owner = getFunctionContaining(a);
                if (owner != null && !owner.getEntryPoint().equals(a)) {
                    removeFunction(owner);
                }
                if (getInstructionAt(a) == null) {
                    clearListing(a);
                    new DisassembleCommand(a, null, true).applyTo(currentProgram, monitor);
                }
                f = createFunction(a, name);
                if (f != null) funcs++;
            }
            if (f != null) {
                if (!f.getName().equals(name)) {
                    f.setName(name, SourceType.IMPORTED);
                    renamed++;
                }
            } else {
                createLabel(a, name, true, SourceType.IMPORTED);
                labels++;
            }
        }
        println("ApplySymbols: " + funcs + " functions created, " + renamed + " renamed, " + labels + " labels");
    }
}
