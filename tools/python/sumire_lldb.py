import lldb


def _record(frame, commands):
    interpreter = frame.GetThread().GetProcess().GetTarget().GetDebugger().GetCommandInterpreter()
    for command in commands:
        result = lldb.SBCommandReturnObject()
        interpreter.HandleCommand(command, result)
        print(result.GetOutput() or result.GetError() or '', end='')


def cpp_throw(frame, _location, _dict):
    _record(frame, ('thread info', 'register read pc lr fp x1', 'thread backtrace -c 20'))
    return False


def objc_throw(frame, _location, _dict):
    _record(frame, ('thread info', 'register read pc lr fp x0', 'thread backtrace -c 20'))
    return False


def cpp_rethrow(frame, _location, _dict):
    _record(frame, ('thread info', 'register read pc lr fp', 'thread backtrace -c 20'))
    return False


def xpc_service(frame, _location, _dict):
    process = frame.GetThread().GetProcess()
    address = frame.FindRegister('x0').GetValueAsUnsigned()
    error = lldb.SBError()
    if address:
        name = process.ReadCStringFromMemory(address, 128, error)
        if error.Success():
            print('XPC Mach service: {!r}'.format(name))
    _record(frame, ('thread info', 'register read pc lr x2', 'thread backtrace -c 10'))
    return False
