    .section .rodata.stub_nso, "a", %progbits
    .balign 16
    .global stub_nso_start
    .global stub_nso_end
stub_nso_start:
    .incbin "build/stub.nso"
stub_nso_end:
