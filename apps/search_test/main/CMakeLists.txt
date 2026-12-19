set(scan ../../cell_scan/main)
idf_component_register(SRCS test.c fft.c ${scan}/pss.c ${scan}/sss.c ${scan}/synth.c
                       PRIV_INCLUDE_DIRS ${scan} PRIV_REQUIRES esp_timer)
