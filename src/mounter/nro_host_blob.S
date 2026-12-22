    .section .rodata.nro_host_nso, "a", %progbits
    .balign 16
    .global nro_host_nso_start
    .global nro_host_nso_end
nro_host_nso_start:
    .incbin "build/nro-host.nso"
nro_host_nso_end:
