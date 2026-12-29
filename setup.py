from setuptools import Extension, setup

setup(
    ext_modules=[
        Extension(
            "secondtake._nbc",
            ["src/secondtake/_nbc.pyx", "codec/nbc.c", "codec/nbl.c"],
            include_dirs=["codec"],
            depends=["codec/nbc.h", "codec/nbl.h", "codec/rans.h", "codec/crc.h"],
            libraries=["m"],
            # exact floating point, so that every machine decodes the same lossy movie
            # Python asks for wrapping integers, which makes the lossy encoder three times slower
            extra_compile_args=["-O3", "-ffp-contract=off", "-fstrict-overflow"],
        )
    ]
)
