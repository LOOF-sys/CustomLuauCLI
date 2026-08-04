# Pure dynamic Luau reassembly

`--reassemble-pure` writes `reassembly.luauasm` while executing the script through the dynamic symbolizer:

```text
custom-luau --reassemble-pure script.luau
```

The output contains one Luau mnemonic plus operands per line. Instruction/AUX word pairs are combined into one readable assembly line.

It intentionally excludes:

- source annotations and source text;
- function/prototype headings;
- PCs, line numbers, instruction counters, and thread/frame IDs;
- symbolic values, provenance records, event headings, and comments;
- execution summaries.

This is execution-order reconstruction, not a static whole-program disassembly. Loops may repeat instructions, branches appear only when taken, and unexecuted functions or paths are absent.

Use `--disassemble` for static bytecode disassembly and `--symbolize [...]` tuple field 2 for a machine-readable CLRBIN container.
