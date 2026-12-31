; ModuleID = 'tests/golden/emit/negative.axon'
source_filename = "tests/golden/emit/negative.axon"

; Function Attrs: nounwind
define i64 @axon.0() #0 {
entry:
  %main.result = alloca i64, align 8
  store i64 -9223372036854775808, ptr %main.result, align 4
  br label %main.exit

main.exit:                                        ; preds = %entry
  %result = load i64, ptr %main.result, align 4
  ret i64 %result
}

attributes #0 = { nounwind }
