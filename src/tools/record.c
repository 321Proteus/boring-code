#include "record.h"
#include "dr_ir_opnd.h"
#include "main.h"
#include "core/format.h"
#include "dr_ir_macros.h"
#include "dr_ir_macros_x86.h"
#include "dr_ir_utils.h"
#include "dr_tools.h"
#include "drreg.h"
#include "drx.h"

void record_x64(void* drcontext, instrlist_t* bb, instr_t* first, app_pc pc, reg_id_t reg) {

    drx_buf_insert_load_buf_ptr(drcontext, trace_buf, bb, first, reg);

    drx_buf_insert_buf_store(drcontext, trace_buf, bb, first,
        reg, DR_REG_NULL,
        OPND_CREATE_INT32((int32_t)(uintptr_t)pc), OPSZ_4,
        offsetof(bc_block_trace_x64_t, pc_low)
    );

    drx_buf_insert_buf_store(drcontext, trace_buf, bb, first,
        reg, DR_REG_NULL,
        OPND_CREATE_INT16((int16_t)((uint64_t)(uintptr_t)pc >> 32)), OPSZ_2,
        offsetof(bc_block_trace_x64_t, pc_mid)
    );

    drx_buf_insert_update_buf_ptr(drcontext, trace_buf, bb, first,
        reg, DR_REG_NULL, sizeof(bc_block_trace_x64_t)
    );

}

void record_x86(void* drcontext, instrlist_t* bb, instr_t* first, app_pc pc, reg_id_t reg) {

    drx_buf_insert_load_buf_ptr(drcontext, trace_buf, bb, first, reg);

    drx_buf_insert_buf_store(drcontext, trace_buf, bb, first,
        reg, DR_REG_NULL,
        OPND_CREATE_INT32((int32_t)(uintptr_t)pc), OPSZ_4,
        offsetof(bc_block_trace_x86_t, pc)
    );

    drx_buf_insert_update_buf_ptr(drcontext, trace_buf, bb, first,
        reg, DR_REG_NULL, sizeof(bc_block_trace_x86_t)
    );

}

void emit_inline_record(void* drcontext, instrlist_t* bb, instr_t* first, app_pc pc) {

    reg_id_t reg;

    if (drreg_reserve_register(drcontext, bb, first, NULL, &reg) != DRREG_SUCCESS ||
        drreg_reserve_aflags(drcontext, bb, first) != DRREG_SUCCESS) {
            dr_printf("Unable to reserve registers for block " PFX "\n", bb);
        // dr_insert_clean_call(drcontext, bb, first, (void*)record_bbl,
        //     false, 1, OPND_CREATE_INTPTR(pc));
        return;
    }

#ifdef X64
    record_x64(drcontext, bb, first, pc, reg);
#else
    record_x86(drcontext, bb, first, pc, reg);
#endif

    drreg_unreserve_register(drcontext, bb, first, reg);
    drreg_unreserve_aflags(drcontext, bb, first);

}