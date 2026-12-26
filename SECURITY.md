# Security

Malum runs macOS bare-metal on non-Apple ARM64 hardware.
It's an experimental research project, and it isn't hardened for multi-user or hostile production use.

Known gaps:

1. arm64e to ARMv8.2-A translation (`malum-xlate/`). The supported processors don't have ARMv8.3-A pointer authentication (`FEAT_PAuth`).
   Static and runtime translation strips the PAC instructions (`PAC*`/`AUT*`/`XPAC*`) and bypasses the
   corecrypto FIPS `__TEXT_EXEC` hash check, which depends on unmodified arm64e opcodes. It's there for
   compatibility and gives you no cryptographic pointer integrity.
2. Metal and display. Shaders run on the CPU inside the calling process. The framebuffer service accepts swaps from
   WindowServer; review its user-client paths before relying on them against hostile local code.
3. Destructive storage operations. Any SD/NVMe flashing tool must make you pick the target explicitly, check
   that it's the right device, and run preflight checks first.

## Reporting a vulnerability

Please report it privately first. Open a GitHub Security Advisory at
`https://github.com/Cam396/projectmalum/security/advisories/new`, or contact the maintainer (`@Cam396`) directly
before disclosing it publicly.

Include the affected module, the exact commit hash, and reproduction steps or the malformed input. Say what the
impact is, for example kernel memory corruption, arbitrary physical DMA/MMIO exposure, privilege escalation or
storage corruption.
