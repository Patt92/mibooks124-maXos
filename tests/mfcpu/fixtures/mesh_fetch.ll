source_filename = "fetch"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v29-apple-macosx27.3.0"

%struct.Triangle = type { i32, [3 x i32], [3 x %struct.Corner] }
%struct.Corner = type { <4 x float>, [4 x [4 x i32]] }
%struct.Draw = type { i64, i32 }

; Function Attrs: mustprogress nounwind
define void @fetch(ptr addrspace(6) noundef writeonly align 16 captures(none) dereferenceable(256) %out, ptr addrspace(3) %grid.0, ptr addrspace(2) noundef readonly captures(none) "air-buffer-no-alias" %draw, ptr addrspace(1) noundef readonly captures(none) "air-buffer-no-alias" %in, ptr addrspace(2) noundef readonly align 4 captures(none) dereferenceable(4) "air-buffer-no-alias" %shift, <3 x i32> noundef %at, <3 x i32> noundef %size) local_unnamed_addr #0 {
entry:
  %0 = extractelement <3 x i32> %at, i64 1
  %1 = extractelement <3 x i32> %size, i64 0
  %mul = mul i32 %1, %0
  %2 = extractelement <3 x i32> %at, i64 0
  %add = add i32 %mul, %2
  %id = getelementptr inbounds %struct.Triangle, ptr addrspace(6) %out, i64 0, i32 0
  store i32 %add, ptr addrspace(6) %id, align 16, !tbaa !27
  %indices = getelementptr inbounds %struct.Draw, ptr addrspace(2) %draw, i64 0, i32 0
  %3 = load i64, ptr addrspace(2) %indices, align 8, !tbaa !32, !alias.scope !35, !noalias !38
  %4 = inttoptr i64 %3 to ptr addrspace(2)
  %mul1 = mul i32 %2, 3
  %idxprom44 = zext i32 %mul1 to i64
  %arrayidx45 = getelementptr inbounds i16, ptr addrspace(2) %4, i64 %idxprom44
  %5 = load i16, ptr addrspace(2) %arrayidx45, align 2, !tbaa !41
  %cmp346 = icmp eq i16 %5, -1
  br i1 %cmp346, label %return, label %if.end.preheader

if.end.preheader:                                 ; preds = %entry
  %6 = load float, ptr addrspace(2) %shift, align 4
  %stride = getelementptr inbounds %struct.Draw, ptr addrspace(2) %draw, i64 0, i32 1
  %7 = load i32, ptr addrspace(2) %stride, align 8, !tbaa !43, !alias.scope !35, !noalias !38
  %8 = tail call fast float @air.convert.f.f32.u.i32(i32 %0) #3
  %mul8 = fmul fast float %8, %6
  %vecinit11 = insertelement <4 x float> <float 0.000000e+00, float poison, float 0.000000e+00, float 0.000000e+00>, float %mul8, i64 1
  br label %if.end

for.body:                                         ; preds = %if.end
  %add2 = add i32 %inc, %mul1
  %idxprom = zext i32 %add2 to i64
  %arrayidx = getelementptr inbounds i16, ptr addrspace(2) %4, i64 %idxprom
  %9 = load i16, ptr addrspace(2) %arrayidx, align 2, !tbaa !41
  %cmp3 = icmp eq i16 %9, -1
  br i1 %cmp3, label %cleanup21, label %if.end, !llvm.loop !44

if.end:                                           ; preds = %for.body, %if.end.preheader
  %10 = phi i16 [ %9, %for.body ], [ %5, %if.end.preheader ]
  %i.03947 = phi i32 [ %inc, %for.body ], [ 0, %if.end.preheader ]
  %conv = zext i16 %10 to i32
  %mul4 = mul i32 %7, %conv
  %idx.ext = zext i32 %mul4 to i64
  %add.ptr = getelementptr inbounds i8, ptr addrspace(1) %in, i64 %idx.ext
  %11 = bitcast ptr addrspace(1) %add.ptr to ptr addrspace(1)
  %12 = load float, ptr addrspace(1) %11, align 4, !alias.scope !46, !noalias !47
  %13 = getelementptr inbounds i8, ptr addrspace(1) %add.ptr, i64 4
  %14 = bitcast ptr addrspace(1) %13 to ptr addrspace(1)
  %15 = load float, ptr addrspace(1) %14, align 4, !alias.scope !46, !noalias !47
  %16 = insertelement <4 x float> <float poison, float poison, float 5.000000e-01, float 1.000000e+00>, float %12, i64 0
  %vecinit6 = insertelement <4 x float> %16, float %15, i64 1
  %add12 = fadd fast <4 x float> %vecinit11, %vecinit6
  %idxprom13 = zext i32 %i.03947 to i64
  %at15 = getelementptr inbounds %struct.Triangle, ptr addrspace(6) %out, i64 0, i32 2, i64 %idxprom13, i32 0
  store <4 x float> %add12, ptr addrspace(6) %at15, align 16, !tbaa !48
  %17 = tail call fast float @air.convert.f.f32.u.i32(i32 %conv) #3
  %arrayidx20 = getelementptr inbounds %struct.Triangle, ptr addrspace(6) %out, i64 0, i32 2, i64 %idxprom13, i32 1, i64 1, i64 0
  %18 = bitcast ptr addrspace(6) %arrayidx20 to ptr addrspace(6)
  store float %17, ptr addrspace(6) %18, align 16, !tbaa !49
  %inc = add nuw nsw i32 %i.03947, 1
  %exitcond.not = icmp eq i32 %inc, 3
  br i1 %exitcond.not, label %for.end, label %for.body, !llvm.loop !44

cleanup21:                                        ; preds = %for.body
  %cmp.le = icmp ult i32 %i.03947, 2
  br i1 %cmp.le, label %return, label %for.end

for.end:                                          ; preds = %cleanup21, %if.end
  tail call void @air.set_threadgroups_per_grid_mesh_properties(ptr addrspace(3) captures(none) %grid.0, <3 x i32> splat (i32 1)) #4
  br label %return

return:                                           ; preds = %for.end, %cleanup21, %entry
  ret void
}

; Function Attrs: mustprogress nounwind willreturn memory(argmem: readwrite)
declare void @air.set_threadgroups_per_grid_mesh_properties(ptr addrspace(3) captures(none), <3 x i32>) local_unnamed_addr #1

; Function Attrs: mustprogress nofree nosync nounwind willreturn memory(none)
declare float @air.convert.f.f32.u.i32(i32) local_unnamed_addr #2

attributes #0 = { mustprogress nounwind "approx-func-fp-math"="true" "frame-pointer"="all" "min-legal-vector-width"="96" "no-builtins" "no-infs-fp-math"="true" "no-nans-fp-math"="true" "no-signed-zeros-fp-math"="true" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "unsafe-fp-math"="true" }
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
!14 = !{ptr @fetch, !15, !16}
!15 = !{}
!16 = !{!17, !20, !21, !23, !24, !25, !26}
!17 = !{i32 0, !"air.payload", !"air.struct_type_info", !18, !"air.arg_type_size", i32 256, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"Triangle", !"air.arg_name", !"out"}
!18 = !{i32 0, i32 4, i32 0, !"uint", !"id", i32 4, i32 4, i32 3, !"uint", !"pad", !"air.struct_type_info", !19, i32 16, i32 80, i32 3, !"Corner", !"corner"}
!19 = !{i32 0, i32 16, i32 0, !"float4", !"at", i32 16, i32 4, i32 16, !"uint", !"more"}
!20 = !{i32 1, !"air.mesh_grid_properties", !"air.arg_type_name", !"mesh_grid_properties", !"air.arg_name", !"grid"}
!21 = !{i32 2, !"air.buffer", !"air.location_index", i32 3, i32 1, !"air.read", !"air.address_space", i32 2, !"air.struct_type_info", !22, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 8, !"air.arg_type_name", !"Draw", !"air.arg_name", !"draw"}
!22 = !{i32 0, i32 8, i32 0, !"long", !"indices", i32 8, i32 4, i32 0, !"uint", !"stride"}
!23 = !{i32 3, !"air.buffer", !"air.location_index", i32 5, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 1, !"air.arg_type_align_size", i32 1, !"air.arg_type_name", !"uchar", !"air.arg_name", !"in"}
!24 = !{i32 4, !"air.buffer", !"air.buffer_size", i32 4, !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"float", !"air.arg_name", !"shift"}
!25 = !{i32 5, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint3", !"air.arg_name", !"at"}
!26 = !{i32 6, !"air.threadgroups_per_grid", !"air.arg_type_name", !"uint3", !"air.arg_name", !"size"}
!27 = !{!28, !29, i64 0}
!28 = !{!"_ZTS8Triangle", !29, i64 0, !30, i64 4, !30, i64 16}
!29 = !{!"int", !30, i64 0}
!30 = !{!"omnipotent char", !31, i64 0}
!31 = !{!"Simple C++ TBAA"}
!32 = !{!33, !34, i64 0}
!33 = !{!"_ZTS4Draw", !34, i64 0, !29, i64 8}
!34 = !{!"long", !30, i64 0}
!35 = !{!36}
!36 = distinct !{!36, !37, !"air-alias-scope-arg(2)"}
!37 = distinct !{!37, !"air-alias-scopes(fetch)"}
!38 = !{!39, !40}
!39 = distinct !{!39, !37, !"air-alias-scope-arg(3)"}
!40 = distinct !{!40, !37, !"air-alias-scope-arg(4)"}
!41 = !{!42, !42, i64 0}
!42 = !{!"short", !30, i64 0}
!43 = !{!33, !29, i64 8}
!44 = distinct !{!44, !45}
!45 = !{!"llvm.loop.mustprogress"}
!46 = !{!39}
!47 = !{!36, !40}
!48 = !{!30, !30, i64 0}
!49 = !{!29, !29, i64 0}
