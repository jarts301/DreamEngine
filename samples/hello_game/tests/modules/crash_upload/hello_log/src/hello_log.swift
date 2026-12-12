// The module's Swift, called from C++ through a C function (ADR 0106).

@_cdecl("dream_hello_log_swift_answer")
public func helloLogSwiftAnswer(_ question: Int32) -> Int32 {
    return question * 2
}
