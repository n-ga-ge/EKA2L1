local cpu = require('eka2l1.cpu')
local events = require('eka2l1.events')

local function keepCtimeText()
    -- Each time a golfer comes up the game prints ctime()'s text and then free()s it.
    -- Open C's ctime() returns one buffer per thread, made on the heap once and reused, so
    -- the next ctime() writes into a freed cell and the second golfer frees it again
    -- (panic USER 44). Leave the buffer to libc: the free() is given a null pointer,
    -- which it ignores.
    cpu.setReg(0, 0)
end

events.registerBreakpointHook('psgolf.exe', 0x69084, 0, 0x2000AFBA,
    keepCtimeText, 0x44324243)
