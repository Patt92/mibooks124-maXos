source_filename = "pass"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v29-apple-macosx27.3.0"

%struct.Triangle = type { i32, [3 x i32], [3 x %struct.Corner] }
%struct.Corner = type { <4 x float>, [4 x [4 x i32]] }

; Function Attrs: nounwind
define void @pass(ptr addrspace(7) %out.coerce, ptr addrspace(6) noundef readonly align 16 captures(none) dereferenceable(256) %in, ptr addrspace(2) noundef readonly align 4 captures(none) dereferenceable(4) "air-buffer-no-alias" %green) local_unnamed_addr #0 {
entry:
  br label %for.body

for.cond.cleanup:                                 ; preds = %for.body
  %0 = load float, ptr addrspace(2) %green, align 4, !tbaa !29, !alias.scope !33
  %id11 = getelementptr inbounds %struct.Triangle, ptr addrspace(6) %in, i64 0, i32 0
  %1 = load i32, ptr addrspace(6) %id11, align 16, !tbaa !36
  tail call void @air.set_primitive_data_mesh.f32(ptr addrspace(7) captures(none) %out.coerce, i32 0, i32 0, float %0) #2
  tail call void @air.set_primitive_id_mesh(ptr addrspace(7) captures(none) %out.coerce, i32 0, i32 %1) #2
  tail call void @air.set_primitive_count_mesh(ptr addrspace(7) captures(none) %out.coerce, i32 1) #2
  ret void

for.body:                                         ; preds = %for.body, %entry
  %i.029 = phi i32 [ 0, %entry ], [ %add, %for.body ]
  %add = add nuw nsw i32 %i.029, 1
  %rem.lhs.trunc = trunc i32 %add to i8
  %rem27 = urem i8 %rem.lhs.trunc, 3
  %idxprom = zext i8 %rem27 to i64
  %at = getelementptr inbounds %struct.Triangle, ptr addrspace(6) %in, i64 0, i32 2, i64 %idxprom, i32 0
  %2 = load <4 x float>, ptr addrspace(6) %at, align 16, !tbaa !39
  %arrayidx8 = getelementptr inbounds %struct.Triangle, ptr addrspace(6) %in, i64 0, i32 2, i64 %idxprom, i32 1, i64 1, i64 0
  %3 = bitcast ptr addrspace(6) %arrayidx8 to ptr addrspace(6)
  %4 = load float, ptr addrspace(6) %3, align 16, !tbaa !40
  tail call void @air.set_position_mesh(ptr addrspace(7) captures(none) %out.coerce, i32 %i.029, <4 x float> %2) #2
  tail call void @air.set_vertex_data_mesh.f32(ptr addrspace(7) captures(none) %out.coerce, i32 0, i32 %i.029, float %4) #2
  %conv.i = trunc i32 %i.029 to i8
  tail call void @air.set_index_mesh(ptr addrspace(7) captures(none) %out.coerce, i32 %i.029, i8 %conv.i) #2
  %exitcond.not = icmp eq i32 %add, 3
  br i1 %exitcond.not, label %for.cond.cleanup, label %for.body, !llvm.loop !41
}

; Function Attrs: mustprogress nounwind willreturn memory(argmem: readwrite)
declare void @air.set_index_mesh(ptr addrspace(7) captures(none), i32, i8) local_unnamed_addr #1

; Function Attrs: mustprogress nounwind willreturn memory(argmem: readwrite)
declare void @air.set_vertex_data_mesh.f32(ptr addrspace(7) captures(none), i32, i32, float) local_unnamed_addr #1

; Function Attrs: mustprogress nounwind willreturn memory(argmem: readwrite)
declare void @air.set_position_mesh(ptr addrspace(7) captures(none), i32, <4 x float>) local_unnamed_addr #1

; Function Attrs: mustprogress nounwind willreturn memory(argmem: readwrite)
declare void @air.set_primitive_count_mesh(ptr addrspace(7) captures(none), i32) local_unnamed_addr #1

; Function Attrs: mustprogress nounwind willreturn memory(argmem: readwrite)
declare void @air.set_primitive_id_mesh(ptr addrspace(7) captures(none), i32, i32) local_unnamed_addr #1

; Function Attrs: mustprogress nounwind willreturn memory(argmem: readwrite)
declare void @air.set_primitive_data_mesh.f32(ptr addrspace(7) captures(none), i32, i32, float) local_unnamed_addr #1

attributes #0 = { nounwind "approx-func-fp-math"="true" "frame-pointer"="all" "min-legal-vector-width"="128" "no-builtins" "no-infs-fp-math"="true" "no-nans-fp-math"="true" "no-signed-zeros-fp-math"="true" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "unsafe-fp-math"="true" }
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
!14 = !{ptr @pass, !15, !16}
!15 = !{}
!16 = !{!17, !25, !28}
!17 = !{i32 0, !"air.mesh", !18, !"air.arg_type_name", !"mesh<V, P, 3, 1, triangle>", !"air.arg_name", !"out"}
!18 = !{!"air.mesh_type_info", !19, !22, i32 3, i32 1, !"air.triangle"}
!19 = !{!20, !21}
!20 = !{!"air.position", !"air.arg_type_name", !"float4", !"air.arg_name", !"at"}
!21 = !{!"air.mesh_vertex_data", i32 0, !"generated(1vf)", !"air.arg_type_name", !"float", !"air.arg_name", !"v"}
!22 = !{!23, !24}
!23 = !{!"air.mesh_primitive_data", i32 0, !"generated(5greenf)", !"air.arg_type_name", !"float", !"air.arg_name", !"green"}
!24 = !{!"air.primitive_id", !"air.arg_type_name", !"uint", !"air.arg_name", !"id"}
!25 = !{i32 1, !"air.payload", !"air.struct_type_info", !26, !"air.arg_type_size", i32 256, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"Triangle", !"air.arg_name", !"in"}
!26 = !{i32 0, i32 4, i32 0, !"uint", !"id", i32 4, i32 4, i32 3, !"uint", !"pad", !"air.struct_type_info", !27, i32 16, i32 80, i32 3, !"Corner", !"corner"}
!27 = !{i32 0, i32 16, i32 0, !"float4", !"at", i32 16, i32 4, i32 16, !"uint", !"more"}
!28 = !{i32 2, !"air.buffer", !"air.buffer_size", i32 4, !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"float", !"air.arg_name", !"green"}
!29 = !{!30, !30, i64 0}
!30 = !{!"float", !31, i64 0}
!31 = !{!"omnipotent char", !32, i64 0}
!32 = !{!"Simple C++ TBAA"}
!33 = !{!34}
!34 = distinct !{!34, !35, !"air-alias-scope-arg(2)"}
!35 = distinct !{!35, !"air-alias-scopes(pass)"}
!36 = !{!37, !38, i64 0}
!37 = !{!"_ZTS8Triangle", !38, i64 0, !31, i64 4, !31, i64 16}
!38 = !{!"int", !31, i64 0}
!39 = !{!31, !31, i64 0}
!40 = !{!38, !38, i64 0}
!41 = distinct !{!41, !42}
!42 = !{!"llvm.loop.mustprogress"}
