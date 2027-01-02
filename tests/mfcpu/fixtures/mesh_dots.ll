source_filename = "dots"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v29-apple-macosx27.3.0"

; Function Attrs: mustprogress nounwind willreturn
define void @dots(ptr addrspace(7) %out.coerce, <3 x i32> noundef %at) local_unnamed_addr #0 {
entry:
  %0 = extractelement <3 x i32> %at, i64 0
  %1 = tail call fast float @air.convert.f.f32.u.i32(i32 %0) #3
  %mul = fmul fast float %1, 5.000000e-01
  %sub = fadd fast float %mul, -7.500000e-01
  %2 = extractelement <3 x i32> %at, i64 1
  %3 = tail call fast float @air.convert.f.f32.u.i32(i32 %2) #3
  %mul2 = fmul fast float %3, 5.000000e-01
  %sub3 = fadd fast float %mul2, -7.500000e-01
  %4 = insertelement <4 x float> <float poison, float poison, float 0.000000e+00, float 1.000000e+00>, float %sub, i64 0
  %vecinit6 = insertelement <4 x float> %4, float %sub3, i64 1
  tail call void @air.set_position_mesh(ptr addrspace(7) captures(none) %out.coerce, i32 0, <4 x float> %vecinit6) #4
  tail call void @air.set_point_size_mesh(ptr addrspace(7) captures(none) %out.coerce, i32 0, float 4.000000e+00) #4
  tail call void @air.set_index_mesh(ptr addrspace(7) captures(none) %out.coerce, i32 0, i8 0) #4
  %cmp = icmp ne i32 %0, 2
  %conv = zext i1 %cmp to i32
  tail call void @air.set_primitive_count_mesh(ptr addrspace(7) captures(none) %out.coerce, i32 %conv) #4
  ret void
}

; Function Attrs: mustprogress nounwind willreturn memory(argmem: readwrite)
declare void @air.set_primitive_count_mesh(ptr addrspace(7) captures(none), i32) local_unnamed_addr #1

; Function Attrs: mustprogress nounwind willreturn memory(argmem: readwrite)
declare void @air.set_index_mesh(ptr addrspace(7) captures(none), i32, i8) local_unnamed_addr #1

; Function Attrs: mustprogress nounwind willreturn memory(argmem: readwrite)
declare void @air.set_point_size_mesh(ptr addrspace(7) captures(none), i32, float) local_unnamed_addr #1

; Function Attrs: mustprogress nounwind willreturn memory(argmem: readwrite)
declare void @air.set_position_mesh(ptr addrspace(7) captures(none), i32, <4 x float>) local_unnamed_addr #1

; Function Attrs: mustprogress nofree nosync nounwind willreturn memory(none)
declare float @air.convert.f.f32.u.i32(i32) local_unnamed_addr #2

attributes #0 = { mustprogress nounwind willreturn "approx-func-fp-math"="true" "frame-pointer"="all" "min-legal-vector-width"="128" "no-builtins" "no-infs-fp-math"="true" "no-nans-fp-math"="true" "no-signed-zeros-fp-math"="true" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "unsafe-fp-math"="true" }
attributes #1 = { mustprogress nounwind willreturn memory(argmem: readwrite) }
attributes #2 = { mustprogress nofree nosync nounwind willreturn memory(none) }
attributes #3 = { nounwind willreturn memory(none) }
attributes #4 = { nounwind willreturn memory(argmem: readwrite) }

!llvm.module.flags = !{!0, !1, !2, !3, !4, !5, !6, !7}
!llvm.ident = !{!8}
!air.version = !{!9}
!air.language_version = !{!10}
!air.compile_options = !{!11, !12, !13}
!air.mesh = !{!14}

!0 = !{i32 1, !"wchar_size", i32 4}
!1 = !{i32 7, !"frame-pointer", i32 2}
!2 = !{i32 7, !"air.max_device_buffers", i32 31}
!3 = !{i32 7, !"air.max_constant_buffers", i32 31}
!4 = !{i32 7, !"air.max_threadgroup_buffers", i32 31}
!5 = !{i32 7, !"air.max_textures", i32 128}
!6 = !{i32 7, !"air.max_read_write_textures", i32 8}
!7 = !{i32 7, !"air.max_samplers", i32 16}
!8 = !{!"Apple metal version 32023.925 (metalfe-32023.925.10)"}
!9 = !{i32 2, i32 9, i32 0}
!10 = !{!"Metal", i32 3, i32 2, i32 0}
!11 = !{!"air.compile.denorms_disable"}
!12 = !{!"air.compile.fast_math_enable"}
!13 = !{!"air.compile.framebuffer_fetch_enable"}
!14 = !{ptr @dots, !15, !16}
!15 = !{}
!16 = !{!17, !22}
!17 = !{i32 0, !"air.mesh", !18, !"air.arg_type_name", !"mesh<PV, void, 1, 1, point>", !"air.arg_name", !"out"}
!18 = !{!"air.mesh_type_info", !19, !15, i32 1, i32 1, !"air.point"}
!19 = !{!20, !21}
!20 = !{!"air.position", !"air.arg_type_name", !"float4", !"air.arg_name", !"at"}
!21 = !{!"air.point_size", !"air.arg_type_name", !"float", !"air.arg_name", !"size"}
!22 = !{i32 1, !"air.threadgroup_position_in_grid", !"air.arg_type_name", !"uint3", !"air.arg_name", !"at"}
