; ModuleID = 'tests/golden/emit/shape_point.axon'
source_filename = "tests/golden/emit/shape_point.axon"

%axon.shape.0 = type { i64, i64 }

; Function Attrs: nounwind
define i64 @axon.0() #0 {
entry:
  %slot.0 = alloca %axon.shape.0, align 8
  %slot.1 = alloca %axon.shape.0, align 8
  %main.result = alloca i64, align 8
  store %axon.shape.0 { i64 1, i64 2 }, ptr %slot.0, align 4
  %load = load %axon.shape.0, ptr %slot.0, align 4
  %call = call %axon.shape.0 @axon.1(%axon.shape.0 %load, i64 3, i64 4)
  store %axon.shape.0 %call, ptr %slot.1, align 4
  %load1 = load %axon.shape.0, ptr %slot.1, align 4
  %fld = extractvalue %axon.shape.0 %load1, 0
  %load2 = load %axon.shape.0, ptr %slot.1, align 4
  %fld3 = extractvalue %axon.shape.0 %load2, 1
  %add = add i64 %fld, %fld3
  store i64 %add, ptr %main.result, align 4
  br label %main.exit

main.exit:                                        ; preds = %entry
  %result = load i64, ptr %main.result, align 4
  ret i64 %result
}

; Function Attrs: nounwind
define %axon.shape.0 @axon.1(%axon.shape.0 %0, i64 %1, i64 %2) #0 {
entry:
  %slot.0 = alloca %axon.shape.0, align 8
  %slot.1 = alloca i64, align 8
  %slot.2 = alloca i64, align 8
  store %axon.shape.0 %0, ptr %slot.0, align 4
  store i64 %1, ptr %slot.1, align 4
  store i64 %2, ptr %slot.2, align 4
  %self = load %axon.shape.0, ptr %slot.0, align 4
  %rfld = extractvalue %axon.shape.0 %self, 0
  %load = load i64, ptr %slot.1, align 4
  %add = add i64 %rfld, %load
  %fgep = getelementptr inbounds nuw %axon.shape.0, ptr %slot.0, i32 0, i32 0
  store i64 %add, ptr %fgep, align 4
  %self1 = load %axon.shape.0, ptr %slot.0, align 4
  %rfld2 = extractvalue %axon.shape.0 %self1, 1
  %load3 = load i64, ptr %slot.2, align 4
  %add4 = add i64 %rfld2, %load3
  %fgep5 = getelementptr inbounds nuw %axon.shape.0, ptr %slot.0, i32 0, i32 1
  store i64 %add4, ptr %fgep5, align 4
  %self6 = load %axon.shape.0, ptr %slot.0, align 4
  ret %axon.shape.0 %self6
}

attributes #0 = { nounwind }
