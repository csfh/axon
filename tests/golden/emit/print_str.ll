; ModuleID = 'tests/golden/emit/print_str.xo'
source_filename = "tests/golden/emit/print_str.xo"

%axon.shape.0 = type { { ptr, i64, ptr } }

@.str.0 = private unnamed_addr constant [5 x i8] c"world"
@.str.1 = private unnamed_addr constant [5 x i8] c"hello"
@str = private unnamed_addr constant [17 x i8] c"greeting{ text: \00", align 1
@str.1 = private unnamed_addr constant [3 x i8] c" }\00", align 1

; Function Attrs: nounwind
define void @axon.0() #0 {
entry:
  %slot.0 = alloca ptr, align 8
  %slot.1 = alloca ptr, align 8
  %slot.2 = alloca ptr, align 8
  %slot.3 = alloca ptr, align 8
  %slot.4 = alloca ptr, align 8
  %slot.5 = alloca ptr, align 8
  %slot.6 = alloca ptr, align 8
  %slot.7 = alloca ptr, align 8
  %slot.8 = alloca ptr, align 8
  %slot.9 = alloca ptr, align 8
  call void @axon.1({ ptr, i64, ptr } { ptr @.str.0, i64 5, ptr null })
  call void @axon.2(%axon.shape.0 { { ptr, i64, ptr } { ptr @.str.1, i64 5, ptr null } })
  ret void
}

; Function Attrs: nounwind
define void @axon.1({ ptr, i64, ptr } %0) #0 {
entry:
  %slot.0 = alloca { ptr, i64, ptr }, align 8
  store { ptr, i64, ptr } %0, ptr %slot.0, align 8
  %load = load { ptr, i64, ptr }, ptr %slot.0, align 8
  %sptr = extractvalue { ptr, i64, ptr } %load, 0
  %slen = extractvalue { ptr, i64, ptr } %load, 1
  call void @axon_print_bytes(ptr %sptr, i64 %slen)
  ret void
}

; Function Attrs: nounwind
define void @axon.2(%axon.shape.0 %0) #0 {
entry:
  %print = alloca { ptr, i64, i64, [103 x i8] }, align 8
  %slot.0 = alloca %axon.shape.0, align 8
  store %axon.shape.0 %0, ptr %slot.0, align 8
  %load = load %axon.shape.0, ptr %slot.0, align 8
  %sbroom = getelementptr inbounds nuw { ptr, i64, i64, [103 x i8] }, ptr %print, i32 0, i32 3
  %sbf = getelementptr inbounds nuw { ptr, i64, i64, [103 x i8] }, ptr %print, i32 0, i32 0
  store ptr %sbroom, ptr %sbf, align 8
  %sbf1 = getelementptr inbounds nuw { ptr, i64, i64, [103 x i8] }, ptr %print, i32 0, i32 1
  store i64 0, ptr %sbf1, align 4
  %sbf2 = getelementptr inbounds nuw { ptr, i64, i64, [103 x i8] }, ptr %print, i32 0, i32 2
  store i64 103, ptr %sbf2, align 4
  call void @axon.fmt.shape.0(ptr %print, %axon.shape.0 %load)
  call void @axon_strbuf_print_destroy(ptr %print)
  ret void
}

; Function Attrs: nounwind
declare void @axon_print_bytes(ptr, i64) #0

define internal void @axon.fmt.shape.0(ptr %0, %axon.shape.0 %1) {
entry:
  %ffld = extractvalue %axon.shape.0 %1, 0
  call void @axon_strbuf_bytes(ptr %0, ptr @str, i64 16)
  %sptr = extractvalue { ptr, i64, ptr } %ffld, 0
  %slen = extractvalue { ptr, i64, ptr } %ffld, 1
  call void @axon_strbuf_str_quoted(ptr %0, ptr %sptr, i64 %slen)
  call void @axon_strbuf_bytes(ptr %0, ptr @str.1, i64 2)
  ret void
}

; Function Attrs: nounwind
declare void @axon_strbuf_bytes(ptr, ptr, i64) #0

; Function Attrs: nounwind
declare void @axon_strbuf_str_quoted(ptr, ptr, i64) #0

; Function Attrs: nounwind
declare void @axon_strbuf_print_destroy(ptr) #0

attributes #0 = { nounwind }
