import type { CodeLanguage } from "../data/content";

export interface Token {
  type:
    | "kw"
    | "type"
    | "reg"
    | "mnemonic"
    | "label"
    | "num"
    | "str"
    | "comment"
    | "attr"
    | "flag"
    | "plain";
  text: string;
}

const AW_KEYWORDS = new Set([
  "pub",
  "fn",
  "extern",
  "struct",
  "union",
  "enum",
  "bitstruct",
  "static",
  "static_assert",
  "local",
  "reg",
  "scope",
  "return",
  "call",
  "else",
  "if",
  "while",
  "loop",
  "match",
  "import",
  "comptime",
  "sizeof",
  "offsetof",
  "fields",
  "unchecked",
  "raw_asm",
  "ignore_result",
  "auto",
]);

const AW_ATTRS = new Set([
  "layout",
  "explicit",
  "abi",
  "frame",
  "fails",
  "must_check",
  "clobbers",
  "guarded",
  "section",
  "sysv64",
  "win64",
  "aapcs64",
  "apple_arm64",
  "win_arm64",
]);

const AW_TYPES = new Set([
  "u8",
  "u16",
  "u32",
  "u64",
  "i8",
  "i16",
  "i32",
  "i64",
  "usize",
  "isize",
  "void",
  "owned",
  "consume",
  "atomic",
  "Item",
  "Res",
]);

const REGISTERS = new Set([
  "rax",
  "rbx",
  "rcx",
  "rdx",
  "rdi",
  "rsi",
  "rbp",
  "rsp",
  "r8",
  "r9",
  "r10",
  "r11",
  "r12",
  "r13",
  "r14",
  "r15",
  "eax",
  "ebx",
  "ecx",
  "edx",
  "edi",
  "esi",
  "x0",
  "x1",
  "x2",
  "sp",
  "lr",
]);

const MNEMONICS = new Set([
  "mov",
  "lea",
  "add",
  "sub",
  "xor",
  "and",
  "or",
  "cmp",
  "test",
  "push",
  "pop",
  "je",
  "jne",
  "jz",
  "jnz",
  "jmp",
  "ret",
  "zero",
  "br.zero",
  "dec",
  "inc",
]);

const BASH_COMMANDS = new Set([
  "git",
  "cd",
  "make",
  "clang",
  "gcc",
  "./build/asmwise",
  "./build/asm2aw",
]);

function findCommentStart(line: string, marker: "//" | ";"): number {
  let inDouble = false;
  let inSingle = false;
  for (let i = 0; i < line.length; i += 1) {
    const ch = line[i];
    if (ch === "\\" && (inDouble || inSingle)) {
      i += 1;
      continue;
    }
    if (ch === '"' && !inSingle) {
      inDouble = !inDouble;
      continue;
    }
    if (ch === "'" && !inDouble) {
      inSingle = !inSingle;
      continue;
    }
    if (!inDouble && !inSingle && line.startsWith(marker, i)) {
      return i;
    }
  }
  return -1;
}

function tokenizeBashLine(line: string): Token[] {
  const trimmed = line.trimStart();
  if (trimmed.startsWith("#")) {
    return [{ type: "comment", text: line }];
  }

  const tokens: Token[] = [];
  const regex = /(--?[a-zA-Z0-9_-]+(?:=[^\s]+)?|"[^"]*"|'[^']*'|`[^`]*`|\S+|\s+)/g;
  let match: RegExpExecArray | null;
  let isFirstWord = true;

  while ((match = regex.exec(line)) !== null) {
    const text = match[0];
    if (/^\s+$/.test(text)) {
      tokens.push({ type: "plain", text });
      continue;
    }
    if (text === "|" || text === "&&") {
      tokens.push({ type: "kw", text });
      isFirstWord = true;
      continue;
    }
    if (text.startsWith('"') || text.startsWith("'") || text.startsWith("`")) {
      tokens.push({ type: "str", text });
    } else if (text.startsWith("-")) {
      tokens.push({ type: "flag", text });
    } else if (isFirstWord && BASH_COMMANDS.has(text)) {
      tokens.push({ type: "mnemonic", text });
    } else if (/^[A-Z0-9_]+=/.test(text)) {
      tokens.push({ type: "attr", text });
    } else {
      tokens.push({ type: "plain", text });
    }
    isFirstWord = false;
  }

  return tokens;
}

function tokenizeCodeLine(line: string, lang: "aw" | "asm"): Token[] {
  const commentIdx = findCommentStart(line, lang === "asm" ? ";" : "//");
  const codePart = commentIdx >= 0 ? line.slice(0, commentIdx) : line;
  const commentPart = commentIdx >= 0 ? line.slice(commentIdx) : "";

  const tokens: Token[] = [];
  const regex =
    /("[^"]*"|br\.zero|[a-zA-Z_][a-zA-Z0-9_]*:|\.[a-zA-Z_][a-zA-Z0-9_]*:?|0x[0-9a-fA-F]+|\b\d+\b|[a-zA-Z_][a-zA-Z0-9_]*|->|@|==|!=|\s+|[^\s\w]+)/g;

  let match: RegExpExecArray | null;
  while ((match = regex.exec(codePart)) !== null) {
    const text = match[0];
    const startIdx = match.index;
    const prevChar = startIdx > 0 ? codePart[startIdx - 1] : undefined;
    const nextChar = codePart[startIdx + text.length];

    if (/^\s+$/.test(text)) {
      tokens.push({ type: "plain", text });
    } else if (text.startsWith('"')) {
      tokens.push({ type: "str", text });
    } else if (text === "br.zero") {
      tokens.push({ type: "mnemonic", text });
    } else if (lang === "asm" && text.endsWith(":") && !text.startsWith(".")) {
      tokens.push({ type: "label", text });
    } else if (text.startsWith(".")) {
      const isFieldAccess = prevChar !== undefined && /[a-zA-Z0-9_\])]/.test(prevChar);
      tokens.push({ type: isFieldAccess ? "plain" : "label", text });
    } else if (/^(?:0x[0-9a-fA-F]+|\d+)$/.test(text)) {
      tokens.push({ type: "num", text });
    } else if (text === "->" || text === "@") {
      tokens.push({ type: "kw", text });
    } else if (lang === "aw" && AW_KEYWORDS.has(text)) {
      tokens.push({ type: "kw", text });
    } else if (lang === "aw" && AW_ATTRS.has(text)) {
      tokens.push({ type: "attr", text });
    } else if (
      lang === "aw" &&
      (AW_TYPES.has(text) || (text === "ptr" && nextChar === "<"))
    ) {
      tokens.push({ type: "type", text });
    } else if (lang === "asm" && (text === "section" || text === "global")) {
      tokens.push({ type: "kw", text });
    } else if (REGISTERS.has(text)) {
      tokens.push({ type: "reg", text });
    } else if (MNEMONICS.has(text)) {
      tokens.push({ type: "mnemonic", text });
    } else {
      tokens.push({ type: "plain", text });
    }
  }

  if (commentPart) {
    tokens.push({ type: "comment", text: commentPart });
  }

  return tokens;
}

export function tokenizeLine(line: string, lang: CodeLanguage): Token[] {
  if (lang === "bash") {
    return tokenizeBashLine(line);
  }
  return tokenizeCodeLine(line, lang);
}
