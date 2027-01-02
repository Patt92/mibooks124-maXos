source_filename = "views"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v29-apple-macosx27.3.0"

; Function Attrs: mustprogress nounwind willreturn memory(argmem: readwrite)
define void @views(ptr addrspace(7) captures(none) %out.coerce) local_unnamed_addr #0 {
entry:
  tail call void @air.set_viewport_array_index_mesh.i32(ptr addrspace(7) captures(none) %out.coerce, i32 0, i32 1) #2
  tail call void @air.set_primitive_count_mesh(ptr addrspace(7) captures(none) %out.coerce, i32 1) #2
  ret void
}

; Function Attrs: mustprogress nounwind willreturn memory(argmem: readwrite)
declare void @air.set_primitive_count_mesh(ptr addrspace(7) captures(none), i32) local_unnamed_addr #1

; Function Attrs: mustprogress nounwind willreturn memory(argmem: readwrite)
declare void @air.set_viewport_array_index_mesh.i32(ptr addrspace(7) captures(none), i32, i32) local_unnamed_addr #1

attributes #0 = { mustprogress nounwind willreturn memory(argmem: readwrite) "approx-func-fp-math"="true" "frame-pointer"="all" "min-legal-vector-width"="0" "no-builtins" "no-infs-fp-math"="true" "no-nans-fp-math"="true" "no-signed-zeros-fp-math"="true" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "unsafe-fp-math"="true" }
attributes #1 = { mustprogress nounwind willreturn memory(argmem: readwrite) }
attributes #2 = { nounwind willreturn memory(argmem: readwrite) }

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
!14 = !{ptr @views, !15, !16}
!15 = !{}
!16 = !{!17}
!17 = !{i32 0, !"air.mesh", !18, !"air.arg_type_name", !"mesh<V, WP, 3, 1, triangle>", !"air.arg_name", !"out"}
!18 = !{!"air.mesh_type_info", !19, !22, i32 3, i32 1, !"air.triangle"}
!19 = !{!20, !21}
!20 = !{!"air.position", !"air.arg_type_name", !"float4", !"air.arg_name", !"at"}
!21 = !{!"air.mesh_vertex_data", i32 0, !"generated(1vf)", !"air.arg_type_name", !"float", !"air.arg_name", !"v"}
!22 = !{!23}
!23 = !{!"air.viewport_array_index", !"air.arg_type_name", !"uint", !"air.arg_name", !"view"}
