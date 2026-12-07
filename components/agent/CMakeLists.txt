# ESP-IDF component. The build on the host uses host/Makefile.
idf_component_register(SRC_DIRS "src"
                       INCLUDE_DIRS "include"
                       PRIV_INCLUDE_DIRS "src"
                       REQUIRES sal)
