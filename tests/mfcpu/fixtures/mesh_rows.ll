source_filename = "rows"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v29-apple-macosx27.3.0"

%struct.Row = type { float }

; Function Attrs: mustprogress nounwind willreturn
define void @rows(ptr addrspace(6) noundef writeonly align 4 captures(none) dereferenceable(4) %out, ptr addrspace(3) %grid.0, <3 x i32> noundef %at) local_unnamed_addr #0 {
entry:
  %0 = extractelement <3 x i32> %at, i64 0
  %1 = tail call fast float @air.convert.f.f32.u.i32(i32 %0) #3
  %y = getelementptr inbounds %struct.Row, ptr addrspace(6) %out, i64 0, i32 0
  store float %1, ptr addrspace(6) %y, align 4, !tbaa !22
  %add = add i32 %0, 1
  %vecinit2 = insertelement <3 x i32> <i32 poison, i32 1, i32 1>, i32 %add, i64 0
  tail call void @air.set_threadgroups_per_grid_mesh_properties(ptr addrspace(3) captures(none) %grid.0, <3 x i32> %vecinit2) #4
  ret void
}

; Function Attrs: mustprogress nounwind willreturn memory(argmem: readwrite)
declare void @air.set_threadgroups_per_grid_mesh_properties(ptr addrspace(3) captures(none), <3 x i32>) local_unnamed_addr #1

; Function Attrs: mustprogress nofree nosync nounwind willreturn memory(none)
declare float @air.convert.f.f32.u.i32(i32) local_unnamed_addr #2

attributes #0 = { mustprogress nounwind willreturn "approx-func-fp-math"="true" "frame-pointer"="all" "min-legal-vector-width"="96" "no-builtins" "no-infs-fp-math"="true" "no-nans-fp-math"="true" "no-signed-zeros-fp-math"="true" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "unsafe-fp-math"="true" }
attributes #1 = { mustprogress nounwind willreturn memory(argmem: readwrite) }
attributes #2 = { mustprogress nofree nosync nounwind willreturn memory(none) }
attributes #3 = { nounwind willreturn memory(none) }
attributes #4 = { nounwind willreturn memory(argmem: readwrite) }

!llvm.module.flags = !{!0, !1, !2, !3, !4, !5, !6, !7}
!llvm.ident = !{!8}
!air.version = !{!9}
!air.language_version = !{!10}
!air.compile_options = !{!11, !12, !13}
!air.object = !{!14}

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
!14 = !{ptr @rows, !15, !16, !21}
!15 = !{}
!16 = !{!17, !19, !20}
!17 = !{i32 0, !"air.payload", !"air.struct_type_info", !18, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"Row", !"air.arg_name", !"out"}
!18 = !{i32 0, i32 4, i32 0, !"float", !"y"}
!19 = !{i32 1, !"air.mesh_grid_properties", !"air.arg_type_name", !"mesh_grid_properties", !"air.arg_name", !"grid"}
!20 = !{i32 2, !"air.threadgroup_position_in_grid", !"air.arg_type_name", !"uint3", !"air.arg_name", !"at"}
!21 = !{!"air.max_mesh_work_groups", i32 8}
!22 = !{!23, !24, i64 0}
!23 = !{!"_ZTS3Row", !24, i64 0}
!24 = !{!"float", !25, i64 0}
!25 = !{!"omnipotent char", !26, i64 0}
!26 = !{!"Simple C++ TBAA"}
