/* Host stand-in for src/mounter/stub_blob.S: a tiny in-rodata blob with the
 * same start/end symbol contract. */
__asm__(
    ".section .rodata.stub_nso,\"a\"\n"
    ".balign 16\n"
    ".global stub_nso_start\n"
    ".global stub_nso_end\n"
    "stub_nso_start:\n"
    ".byte 0x4e, 0x53, 0x4f, 0x30, 0x00, 0x01, 0x02, 0x03\n"
    ".byte 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b\n"
    "stub_nso_end:\n"
    ".text\n"
);
