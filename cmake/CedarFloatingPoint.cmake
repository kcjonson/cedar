# cedar_strict_floating_point(<target>): compile <target>'s own sources with no
# floating-point contraction, so a*b+c is never fused into an FMA and the result is
# the same on every platform and at every optimisation level. The tessellator's
# predicates and the pixel-exact tests rely on it. PRIVATE: it changes how cedar's
# sources are compiled, not how a consumer's are.
function(cedar_strict_floating_point target)
    target_compile_options(${target} PRIVATE
        $<$<AND:$<CXX_COMPILER_ID:GNU,Clang,AppleClang>,$<NOT:$<CXX_COMPILER_FRONTEND_VARIANT:MSVC>>>:-ffp-contract=off>
    )
endfunction()
