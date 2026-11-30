// Room codes (spec section 3): 8 symbols from an alphabet nobody misreads.

import { randomBytes } from '@noble/hashes/utils.js';

export const ALPHABET = 'ABCDEFHJKMNPRTUVWXYZ34579';
export const CODE_LENGTH = 8;

/** a fresh code in canonical form, "HK4M7TRW" */
export function generateCode(): string {
  let code = '';
  while (code.length < CODE_LENGTH) {
    for (const b of randomBytes(16)) {
      if (b < 250 && code.length < CODE_LENGTH) code += ALPHABET[b % 25];
    }
  }
  return code;
}

/** the canonical code in what a person typed or pasted, or null when it is not one */
export function parseCode(text: string): string | null {
  let s = text.trim().replace(/^[A-Za-z][A-Za-z0-9+.-]*:\/\//, '');
  s = s.replace(/[- \t]/g, '').replace(/[a-z]/g, (c) => c.toUpperCase());
  if (s.length !== CODE_LENGTH) return null;
  for (const c of s) if (!ALPHABET.includes(c)) return null;
  return s;
}

/** "HK4M-7TRW" */
export function displayCode(code: string): string {
  return code.length === CODE_LENGTH ? `${code.slice(0, 4)}-${code.slice(4)}` : code;
}
