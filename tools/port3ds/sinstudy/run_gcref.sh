#!/bin/sh
# Host build of the GameCube sin/cos checks (gcref_test.c) and the gc_sincosf test (gcsincos_test.c).
# Run from the repo root:  tools/port3ds/sinstudy/run_gcref.sh [workdir]   (default build/sinstudy)
#   <workdir>/gcref fma|xcheck|soft|strict|compare        reference checks (gcref_test.c)
#   <workdir>/gcsincos exhaustive|timing                   gc_sincosf against the reference (gcsincos_test.c)
#   <workdir>/gcsincos_tight exhaustive                     the same with every error bound / 2
set -e
R=$(pwd)
W=${1:-build/sinstudy}
mkdir -p "$W"
M=libs/msl/src/MSL_C.PPCEABI.bare.H.a
S=tools/port3ds/sinstudy
G=port3ds/gcmath
CF="-O2 -fopenmp -w -I$S -I$G"
# MSL fdlibm, strict (no fused operations): what the port's newlib double sin/cos compute
for f in s_sin s_cos k_sin k_cos e_rem_pio2 k_rem_pio2; do cp $M/$f.c "$W/strict_$f.c"; done
sed -i 's/^double sin(double x)/double msl_sin(double x)/' "$W/strict_s_sin.c"
sed -i 's/^double cos(double x)/double msl_cos(double x)/' "$W/strict_s_cos.c"
# MSL fdlibm, GCC's own fusions (-mfma): an independent check of the transcription
for f in s_sin s_cos k_sin k_cos e_rem_pio2 k_rem_pio2; do cp $M/$f.c "$W/fused_$f.c"; done
sed -i 's/^double sin(double x)/double fu_sin(double x)/' "$W/fused_s_sin.c"
sed -i 's/^double cos(double x)/double fu_cos(double x)/' "$W/fused_s_cos.c"
FUR="-D__kernel_sin=fu_ksin -D__kernel_cos=fu_kcos -D__ieee754_rem_pio2=fu_rem -D__kernel_rem_pio2=fu_krem"
cd "$W"
for f in s_sin s_cos k_sin k_cos e_rem_pio2 k_rem_pio2; do
    gcc -O2 -w -ffp-contract=off -I"$R/$S" -c strict_$f.c -o strict_$f.o
    gcc -O2 -w -mfma -ffp-contract=fast $FUR -I"$R/$S" -c fused_$f.c -o fused_$f.o
done
cd "$R"
gcc $CF -ffp-contract=off -DGCM_HOST_FMA -c $G/gc_fdlibm.c -o "$W/gc_fdlibm_hw.o"
gcc $CF -ffp-contract=off -Dgcm_sin=gcs_sin -Dgcm_cos=gcs_cos -Dgcm_fma=gcs_fma -c $G/gc_fdlibm.c -o "$W/gc_fdlibm_soft.o"
gcc $CF -ffp-contract=off -c $S/gcref_test.c -o "$W/gcref_test.o"
gcc -fopenmp -o "$W/gcref" "$W/gcref_test.o" "$W/gc_fdlibm_hw.o" "$W/gc_fdlibm_soft.o" "$W"/strict_*.o "$W"/fused_*.o -lm
if [ -f $S/gcsincos_test.c ]; then
    # the library under test: its slow path uses the software fma, as on the console
    gcc $CF -ffp-contract=off -DGCS_STATS -c $G/gc_sincosf.c -o "$W/gc_sincosf.o"
    gcc $CF -ffp-contract=off -DGCS_STATS -DGCS_ERR_SHIFT=1 -c $G/gc_sincosf.c -o "$W/gc_sincosf_tight.o"
    gcc $CF -ffp-contract=off -c $G/gc_fdlibm.c -o "$W/gc_fdlibm_lib.o"
    gcc $CF -ffp-contract=off -Dgcm_sin=gch_sin -Dgcm_cos=gch_cos -Dgcm_fma=gch_fma -DGCM_HOST_FMA -c $G/gc_fdlibm.c -o "$W/gc_fdlibm_ref.o"
    gcc $CF -ffp-contract=off -c $S/gcsincos_test.c -o "$W/gcsincos_test.o"
    for v in "" _tight; do
        gcc -fopenmp -o "$W/gcsincos$v" "$W/gcsincos_test.o" "$W/gc_sincosf$v.o" "$W/gc_fdlibm_lib.o" "$W/gc_fdlibm_ref.o" "$W"/strict_*.o -lm
    done
fi
echo "built in $W"
