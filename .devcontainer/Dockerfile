FROM espressif/idf:v5.4.2
RUN apt-get update && apt-get install -y --no-install-recommends \
    clang-format clang-tidy cppcheck gdb-multiarch usbutils openssl \
    python3-venv nodejs npm ca-certificates libjpeg-dev \
    && rm -rf /var/lib/apt/lists/*
ENV IDF_TARGET=esp32s3
