source_filename = "cells"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v29-apple-macosx27.3.0"

%struct.Row = type { float }

; Function Attrs: mustprogress nounwind
define void @cells(ptr addrspace(7) %out.coerce, ptr addrspace(6) noundef readonly align 4 captures(none) dereferenceable(4) %row, <3 x i32> noundef %at, <3 x i32> noundef %size, ptr addrspace(1) %colours.coerce, ptr addrspace(2) noundef readonly align 4 captures(none) dereferenceable(4) "air-buffer-no-alias" %cell) local_unnamed_addr #0 {
entry:
  %0 = extractelement <3 x i32> %at, i64 0
  %y = getelementptr inbounds %struct.Row, ptr addrspace(6) %row, i64 0, i32 0
  %1 = load float, ptr addrspace(6) %y, align 4, !tbaa !32
  %2 = load float, ptr addrspace(2) %cell, align 4, !tbaa !37, !alias.scope !38, !noalias !41
  %splat.splatinsert = insertelement <2 x float> poison, float %2, i64 0
  %splat.splat = shufflevector <2 x float> %splat.splatinsert, <2 x float> poison, <2 x i32> zeroinitializer
  %vecinit11 = insertelement <2 x i32> undef, i32 %0, i64 0
  %3 = tail call i32 @air.convert.u.i32.f.f32(float %1) #5
  %vecinit13 = insertelement <2 x i32> %vecinit11, i32 %3, i64 1
  br label %for.body

for.cond.cleanup:                                 ; preds = %for.body
  tail call void @air.set_indices_mesh.v4i8(ptr addrspace(7) captures(none) %out.coerce, i32 0, <4 x i8> <i8 0, i8 1, i8 2, i8 2>) #6
  tail call void @air.set_indices_mesh.v2i8(ptr addrspace(7) captures(none) %out.coerce, i32 4, <2 x i8> <i8 1, i8 3>) #6
  %4 = extractelement <3 x i32> %size, i64 0
  tail call void @air.set_primitive_data_mesh.i32(ptr addrspace(7) captures(none) %out.coerce, i32 0, i32 0, i32 %4) #6
  tail call void @air.set_primitive_culled_mesh(ptr addrspace(7) captures(none) %out.coerce, i32 0, i1 false) #6
  %cmp18 = icmp eq i32 %0, 1
  tail call void @air.set_primitive_data_mesh.i32(ptr addrspace(7) captures(none) %out.coerce, i32 0, i32 1, i32 %4) #6
  tail call void @air.set_primitive_culled_mesh(ptr addrspace(7) captures(none) %out.coerce, i32 1, i1 %cmp18) #6
  tail call void @air.set_primitive_count_mesh(ptr addrspace(7) captures(none) %out.coerce, i32 2) #6
  ret void

for.body:                                         ; preds = %for.body, %entry
  %i.045 = phi i32 [ 0, %entry ], [ %inc, %for.body ]
  %and = and i32 %i.045, 1
  %add = add i32 %and, %0
  %5 = tail call fast float @air.convert.f.f32.u.i32(i32 %add) #5
  %vecinit = insertelement <2 x float> undef, float %5, i64 0
  %shr = lshr i32 %i.045, 1
  %6 = tail call fast float @air.convert.f.f32.u.i32(i32 %shr) #5
  %add2 = fadd fast float %6, %1
  %vecinit3 = insertelement <2 x float> %vecinit, float %add2, i64 1
  %mul = fmul fast <2 x float> %vecinit3, %splat.splat
  %sub = fadd fast <2 x float> %mul, splat (float -1.000000e+00)
  %vecinit6 = shufflevector <2 x float> %sub, <2 x float> poison, <4 x i32> <i32 0, i32 1, i32 poison, i32 poison>
  %vecinit8 = shufflevector <4 x float> %vecinit6, <4 x float> <float poison, float poison, float 0.000000e+00, float 1.000000e+00>, <4 x i32> <i32 0, i32 1, i32 6, i32 7>
  %7 = extractelement <2 x float> %sub, i64 0
  %cmp10 = fcmp fast olt float %7, 5.000000e-01
  %cond = select i1 %cmp10, i32 1, i32 -1
  %8 = tail call fast float @air.convert.f.f32.s.i32(i32 %cond) #5
  %9 = tail call ptr addrspace(2) @air.get_read_sampler() #7
  %10 = tail call { <4 x float>, i8 } @air.read_texture_2d.v4f32(ptr addrspace(1) readonly captures(none) %colours.coerce, ptr addrspace(2) %9, <2 x i32> %vecinit13, <2 x i32> zeroinitializer, i32 0, i32 0) #8
  %11 = extractvalue { <4 x float>, i8 } %10, 0
  %12 = shufflevector <4 x float> %11, <4 x float> poison, <2 x i32> <i32 0, i32 1>
  %13 = tail call fast <2 x half> @air.convert.f.v2f16.f.v2f32(<2 x float> %12) #5
  tail call void @air.set_position_mesh(ptr addrspace(7) captures(none) %out.coerce, i32 %i.045, <4 x float> %vecinit8) #6
  tail call void @air.set_clip_distance_mesh(ptr addrspace(7) captures(none) %out.coerce, i32 0, i32 %i.045, float %8) #6
  tail call void @air.set_vertex_data_mesh.v2f16(ptr addrspace(7) captures(none) %out.coerce, i32 0, i32 %i.045, <2 x half> %13) #6
  %inc = add nuw nsw i32 %i.045, 1
  %exitcond.not = icmp eq i32 %inc, 4
  br i1 %exitcond.not, label %for.cond.cleanup, label %for.body, !llvm.loop !43
}

; Function Attrs: mustprogress nounwind willreturn memory(argmem: readwrite)
declare void @air.set_vertex_data_mesh.v2f16(ptr addrspace(7) captures(none), i32, i32, <2 x half>) local_unnamed_addr #1

; Function Attrs: mustprogress nounwind willreturn memory(argmem: readwrite)
declare void @air.set_clip_distance_mesh(ptr addrspace(7) captures(none), i32, i32, float) local_unnamed_addr #1

; Function Attrs: mustprogress nounwind willreturn memory(argmem: readwrite)
declare void @air.set_position_mesh(ptr addrspace(7) captures(none), i32, <4 x float>) local_unnamed_addr #1

; Function Attrs: mustprogress nofree nosync nounwind willreturn memory(none)
declare <2 x half> @air.convert.f.v2f16.f.v2f32(<2 x float>) local_unnamed_addr #2

; Function Attrs: mustprogress nofree nounwind willreturn memory(argmem: read)
declare { <4 x float>, i8 } @air.read_texture_2d.v4f32(ptr addrspace(1) readonly captures(none), ptr addrspace(2), <2 x i32>, <2 x i32>, i32, i32) local_unnamed_addr #3

; Function Attrs: mustprogress nofree nounwind willreturn memory(inaccessiblemem: read)
declare ptr addrspace(2) @air.get_read_sampler() local_unnamed_addr #4

; Function Attrs: mustprogress nofree nosync nounwind willreturn memory(none)
declare float @air.convert.f.f32.s.i32(i32) local_unnamed_addr #2

; Function Attrs: mustprogress nofree nosync nounwind willreturn memory(none)
declare float @air.convert.f.f32.u.i32(i32) local_unnamed_addr #2

; Function Attrs: mustprogress nounwind willreturn memory(argmem: readwrite)
declare void @air.set_primitive_count_mesh(ptr addrspace(7) captures(none), i32) local_unnamed_addr #1

; Function Attrs: mustprogress nounwind willreturn memory(argmem: readwrite)
declare void @air.set_primitive_culled_mesh(ptr addrspace(7) captures(none), i32, i1) local_unnamed_addr #1

; Function Attrs: mustprogress nounwind willreturn memory(argmem: readwrite)
declare void @air.set_primitive_data_mesh.i32(ptr addrspace(7) captures(none), i32, i32, i32) local_unnamed_addr #1

; Function Attrs: mustprogress nounwind willreturn memory(argmem: readwrite)
declare void @air.set_indices_mesh.v2i8(ptr addrspace(7) captures(none), i32, <2 x i8>) local_unnamed_addr #1

; Function Attrs: mustprogress nounwind willreturn memory(argmem: readwrite)
declare void @air.set_indices_mesh.v4i8(ptr addrspace(7) captures(none), i32, <4 x i8>) local_unnamed_addr #1

; Function Attrs: mustprogress nofree nosync nounwind willreturn memory(none)
declare i32 @air.convert.u.i32.f.f32(float) local_unnamed_addr #2

attributes #0 = { mustprogress nounwind "approx-func-fp-math"="true" "frame-pointer"="all" "min-legal-vector-width"="128" "no-builtins" "no-infs-fp-math"="true" "no-nans-fp-math"="true" "no-signed-zeros-fp-math"="true" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "unsafe-fp-math"="true" }
attributes #1 = { mustprogress nounwind willreturn memory(argmem: readwrite) }
attributes #2 = { mustprogress nofree nosync nounwind willreturn memory(none) }
attributes #3 = { mustprogress nofree nounwind willreturn memory(argmem: read) }
attributes #4 = { mustprogress nofree nounwind willreturn memory(inaccessiblemem: read) }
attributes #5 = { nounwind willreturn memory(none) }
attributes #6 = { nounwind willreturn memory(argmem: readwrite) }
attributes #7 = { nounwind willreturn memory(inaccessiblemem: read) }
attributes #8 = { nounwind willreturn memory(argmem: read) }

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
!14 = !{ptr @cells, !15, !16}
!15 = !{}
!16 = !{!17, !26, !28, !29, !30, !31}
!17 = !{i32 0, !"air.mesh", !18, !"air.arg_type_name", !"mesh<CV, CP, 4, 6, triangle>", !"air.arg_name", !"out"}
!18 = !{!"air.mesh_type_info", !19, !23, i32 4, i32 6, !"air.triangle"}
!19 = !{!20, !21, !22}
!20 = !{!"air.position", !"air.arg_type_name", !"float4", !"air.arg_name", !"at"}
!21 = !{!"air.clip_distance", !"air.clip_distance_array_size", i32 1, !"air.arg_type_name", !"float", !"air.arg_name", !"clip"}
!22 = !{!"air.mesh_vertex_data", i32 0, !"generated(1cDv2_Dh)", !"air.arg_type_name", !"half2", !"air.arg_name", !"c"}
!23 = !{!24, !25}
!24 = !{!"air.mesh_primitive_data", i32 0, !"generated(1nj)", !"air.arg_type_name", !"uint", !"air.arg_name", !"n"}
!25 = !{!"air.primitive_culled", !"air.arg_type_name", !"bool", !"air.arg_name", !"gone"}
!26 = !{i32 1, !"air.payload", !"air.struct_type_info", !27, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"Row", !"air.arg_name", !"row"}
!27 = !{i32 0, i32 4, i32 0, !"float", !"y"}
!28 = !{i32 2, !"air.threadgroup_position_in_grid", !"air.arg_type_name", !"uint3", !"air.arg_name", !"at"}
!29 = !{i32 3, !"air.threadgroups_per_grid", !"air.arg_type_name", !"uint3", !"air.arg_name", !"size"}
!30 = !{i32 4, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.sample", !"air.arg_type_name", !"texture2d<float, sample>", !"air.arg_name", !"colours"}
!31 = !{i32 5, !"air.buffer", !"air.buffer_size", i32 4, !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"float", !"air.arg_name", !"cell"}
!32 = !{!33, !34, i64 0}
!33 = !{!"_ZTS3Row", !34, i64 0}
!34 = !{!"float", !35, i64 0}
!35 = !{!"omnipotent char", !36, i64 0}
!36 = !{!"Simple C++ TBAA"}
!37 = !{!34, !34, i64 0}
!38 = !{!39}
!39 = distinct !{!39, !40, !"air-alias-scope-arg(5)"}
!40 = distinct !{!40, !"air-alias-scopes(cells)"}
!41 = !{!42}
!42 = distinct !{!42, !40, !"air-alias-scope-textures"}
!43 = distinct !{!43, !44}
!44 = !{!"llvm.loop.mustprogress"}
