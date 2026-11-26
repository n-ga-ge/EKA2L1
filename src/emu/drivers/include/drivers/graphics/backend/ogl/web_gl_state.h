// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// A record of the WebGL state the driver asks for, kept by the driver's own
// calls, so that asking does not go to the browser.
//
// In a browser the context lives in another process. Setting state is queued;
// asking for it is not: `getParameter` for a blend factor, the scissor box,
// the colour mask or a pixel store value stops the graphics thread until the
// GPU process has worked through everything queued before and answered, which
// measured 0.3 to 0.9 ms a question in Chrome and more in Firefox (bindings,
// the viewport and `isEnabled` are answered by the page's side and cost
// microseconds; those are left alone). The frontend saves and restores the
// state around every frame it presents (ogl_graphics_driver::save_gl_state),
// seven such questions a frame, which was most of the graphics thread's time.
//
// This header is included by ios_gl_loader.h on the web only, after the GLES
// headers. It replaces, by macro, the few calls that set such state with ones
// that also write it down, and glGetIntegerv / glGetBooleanv with ones that
// answer from the record. No file of the backend changes for it.
//
// What keeps the record true:
// - A value is unknown until the driver has set it or asked for it once; an
//   unknown value is asked of the browser, and the answer kept.
// - A call the context would refuse (an enum it does not know, a negative
//   size) leaves the context's state as it was, so the record forgets the
//   value instead of believing the call.
// - Only the graphics thread touches the context, and so the record.
// - A new context forgets everything (forget(), called by the web context).
//   A context the browser takes away and gives back is not one: it comes back
//   with nothing in it (no texture, no program), the driver cannot go on with
//   it, and the page asks for a reload. The record is as stale then as every
//   handle the driver holds.
//
// With EKA2L1_WEB_GL_STATE_CHECK defined, every answer from the record is
// compared with the browser's, and a difference is logged: a build for
// testing this file, slow by design.

#include <common/platform.h>

#if !EKA2L1_PLATFORM(WEB)
#error "web_gl_state.h is for the web build only."
#endif

#include <GLES3/gl3.h>

#if defined(EKA2L1_WEB_GL_STATE_CHECK)
#include <cstdio>
#endif

namespace eka2l1::drivers::webgl {
    struct state_record {
        bool blend_func_known = false;
        GLint blend_func[4] = {}; // source RGB, destination RGB, source alpha, destination alpha

        bool blend_equation_known = false;
        GLint blend_equation[2] = {}; // RGB, alpha

        bool scissor_known = false;
        GLint scissor[4] = {};

        bool active_texture_known = false;
        GLint active_texture = 0;

        bool color_mask_known = false;
        GLboolean color_mask[4] = {};

        // GL_UNPACK_ALIGNMENT, GL_UNPACK_ROW_LENGTH, GL_PACK_ALIGNMENT, GL_PACK_ROW_LENGTH
        bool pixel_store_known[4] = {};
        GLint pixel_store[4] = {};

        // These never change in the life of a context.
        bool line_width_range_known = false;
        GLint line_width_range[2] = {};

        bool max_color_attachments_known = false;
        GLint max_color_attachments = 0;
    };

    inline state_record record;

    /// A new context starts from its defaults, whatever the last one was left in.
    inline void forget() {
        record = state_record{};
    }

    inline bool valid_blend_factor(const GLenum factor) {
        // The constant factors are left out on purpose: WebGL refuses some
        // pairs of them, so a call with one is not believed (see above).
        return (factor == GL_ZERO) || (factor == GL_ONE) || ((factor >= GL_SRC_COLOR) && (factor <= GL_SRC_ALPHA_SATURATE));
    }

    inline bool valid_blend_equation(const GLenum equation) {
        return (equation == GL_FUNC_ADD) || (equation == GL_FUNC_SUBTRACT) || (equation == GL_FUNC_REVERSE_SUBTRACT)
            || (equation == GL_MIN) || (equation == GL_MAX);
    }

    inline int pixel_store_slot(const GLenum name) {
        switch (name) {
        case GL_UNPACK_ALIGNMENT:
            return 0;
        case GL_UNPACK_ROW_LENGTH:
            return 1;
        case GL_PACK_ALIGNMENT:
            return 2;
        case GL_PACK_ROW_LENGTH:
            return 3;
        default:
            return -1;
        }
    }

    inline void blend_func_separate(const GLenum source_rgb, const GLenum destination_rgb, const GLenum source_alpha,
        const GLenum destination_alpha) {
        glBlendFuncSeparate(source_rgb, destination_rgb, source_alpha, destination_alpha);

        record.blend_func_known = valid_blend_factor(source_rgb) && valid_blend_factor(destination_rgb)
            && valid_blend_factor(source_alpha) && valid_blend_factor(destination_alpha);
        record.blend_func[0] = static_cast<GLint>(source_rgb);
        record.blend_func[1] = static_cast<GLint>(destination_rgb);
        record.blend_func[2] = static_cast<GLint>(source_alpha);
        record.blend_func[3] = static_cast<GLint>(destination_alpha);
    }

    inline void blend_func(const GLenum source, const GLenum destination) {
        blend_func_separate(source, destination, source, destination);
    }

    inline void blend_equation_separate(const GLenum rgb, const GLenum alpha) {
        glBlendEquationSeparate(rgb, alpha);

        record.blend_equation_known = valid_blend_equation(rgb) && valid_blend_equation(alpha);
        record.blend_equation[0] = static_cast<GLint>(rgb);
        record.blend_equation[1] = static_cast<GLint>(alpha);
    }

    inline void blend_equation(const GLenum equation) {
        blend_equation_separate(equation, equation);
    }

    inline void scissor(const GLint x, const GLint y, const GLsizei width, const GLsizei height) {
        glScissor(x, y, width, height);

        record.scissor_known = (width >= 0) && (height >= 0);
        record.scissor[0] = x;
        record.scissor[1] = y;
        record.scissor[2] = width;
        record.scissor[3] = height;
    }

    inline void active_texture(const GLenum unit) {
        glActiveTexture(unit);

        // Every WebGL2 context has at least 32 units; one beyond is not believed.
        record.active_texture_known = (unit >= GL_TEXTURE0) && (unit < GL_TEXTURE0 + 32);
        record.active_texture = static_cast<GLint>(unit);
    }

    inline void color_mask(const GLboolean red, const GLboolean green, const GLboolean blue, const GLboolean alpha) {
        glColorMask(red, green, blue, alpha);

        record.color_mask_known = true;
        record.color_mask[0] = red ? GL_TRUE : GL_FALSE;
        record.color_mask[1] = green ? GL_TRUE : GL_FALSE;
        record.color_mask[2] = blue ? GL_TRUE : GL_FALSE;
        record.color_mask[3] = alpha ? GL_TRUE : GL_FALSE;
    }

    inline void pixel_storei(const GLenum name, const GLint value) {
        glPixelStorei(name, value);

        const int slot = pixel_store_slot(name);
        if (slot >= 0) {
            const bool alignment = (name == GL_UNPACK_ALIGNMENT) || (name == GL_PACK_ALIGNMENT);
            record.pixel_store_known[slot] = alignment ? ((value == 1) || (value == 2) || (value == 4) || (value == 8)) : (value >= 0);
            record.pixel_store[slot] = value;
        }
    }

#if defined(EKA2L1_WEB_GL_STATE_CHECK)
    /// Says once that this is the checking build, and counts the answers checked.
    inline void checked() {
        static unsigned long count = 0;

        if ((count == 0) || (count == 1000) || (count == 100000)) {
            std::fprintf(stderr, "web_gl_state: checking every answer against the context (%lu so far)\n", count);
        }

        count++;
    }

    inline void check(const GLenum name, const GLint *told, const int count) {
        GLint real[4] = {};
        glGetIntegerv(name, real);
        checked();

        for (int i = 0; i < count; i++) {
            if (real[i] != told[i]) {
                std::fprintf(stderr, "web_gl_state: 0x%X[%d] is %d in the context and %d in the record\n", name, i, real[i], told[i]);
            }
        }
    }
#else
    inline void check(const GLenum, const GLint *, const int) {
    }
#endif

    inline void get_integerv(const GLenum name, GLint *out) {
        switch (name) {
        case GL_BLEND_SRC_RGB:
        case GL_BLEND_DST_RGB:
        case GL_BLEND_SRC_ALPHA:
        case GL_BLEND_DST_ALPHA: {
            if (!record.blend_func_known) {
                glGetIntegerv(GL_BLEND_SRC_RGB, &record.blend_func[0]);
                glGetIntegerv(GL_BLEND_DST_RGB, &record.blend_func[1]);
                glGetIntegerv(GL_BLEND_SRC_ALPHA, &record.blend_func[2]);
                glGetIntegerv(GL_BLEND_DST_ALPHA, &record.blend_func[3]);
                record.blend_func_known = true;
            }

            *out = record.blend_func[(name == GL_BLEND_SRC_RGB) ? 0 : ((name == GL_BLEND_DST_RGB) ? 1 : ((name == GL_BLEND_SRC_ALPHA) ? 2 : 3))];
            check(name, out, 1);
            return;
        }

        case GL_BLEND_EQUATION_RGB:
        case GL_BLEND_EQUATION_ALPHA: {
            if (!record.blend_equation_known) {
                glGetIntegerv(GL_BLEND_EQUATION_RGB, &record.blend_equation[0]);
                glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &record.blend_equation[1]);
                record.blend_equation_known = true;
            }

            *out = record.blend_equation[(name == GL_BLEND_EQUATION_RGB) ? 0 : 1];
            check(name, out, 1);
            return;
        }

        case GL_SCISSOR_BOX: {
            if (!record.scissor_known) {
                glGetIntegerv(GL_SCISSOR_BOX, record.scissor);
                record.scissor_known = true;
            }

            for (int i = 0; i < 4; i++) {
                out[i] = record.scissor[i];
            }

            check(name, out, 4);
            return;
        }

        case GL_ACTIVE_TEXTURE: {
            if (!record.active_texture_known) {
                glGetIntegerv(GL_ACTIVE_TEXTURE, &record.active_texture);
                record.active_texture_known = true;
            }

            *out = record.active_texture;
            check(name, out, 1);
            return;
        }

        case GL_ALIASED_LINE_WIDTH_RANGE: {
            if (!record.line_width_range_known) {
                glGetIntegerv(GL_ALIASED_LINE_WIDTH_RANGE, record.line_width_range);
                record.line_width_range_known = true;
            }

            out[0] = record.line_width_range[0];
            out[1] = record.line_width_range[1];
            check(name, out, 2);
            return;
        }

        case GL_MAX_COLOR_ATTACHMENTS: {
            if (!record.max_color_attachments_known) {
                glGetIntegerv(GL_MAX_COLOR_ATTACHMENTS, &record.max_color_attachments);
                record.max_color_attachments_known = true;
            }

            *out = record.max_color_attachments;
            check(name, out, 1);
            return;
        }

        default:
            break;
        }

        const int slot = pixel_store_slot(name);
        if (slot >= 0) {
            if (!record.pixel_store_known[slot]) {
                glGetIntegerv(name, &record.pixel_store[slot]);
                record.pixel_store_known[slot] = true;
            }

            *out = record.pixel_store[slot];
            check(name, out, 1);
            return;
        }

        glGetIntegerv(name, out);
    }

    inline void get_booleanv(const GLenum name, GLboolean *out) {
        if (name != GL_COLOR_WRITEMASK) {
            glGetBooleanv(name, out);
            return;
        }

        if (!record.color_mask_known) {
            glGetBooleanv(GL_COLOR_WRITEMASK, record.color_mask);
            record.color_mask_known = true;
        }

        for (int i = 0; i < 4; i++) {
            out[i] = record.color_mask[i];
        }

#if defined(EKA2L1_WEB_GL_STATE_CHECK)
        GLboolean real[4] = {};
        glGetBooleanv(GL_COLOR_WRITEMASK, real);
        checked();

        for (int i = 0; i < 4; i++) {
            if (real[i] != out[i]) {
                std::fprintf(stderr, "web_gl_state: the colour mask[%d] is %d in the context and %d in the record\n", i, real[i], out[i]);
            }
        }
#endif
    }
}

// From here on the backend's own calls go through the record. The functions
// above were compiled before these lines, so they call the real ones.
#define glBlendFunc ::eka2l1::drivers::webgl::blend_func
#define glBlendFuncSeparate ::eka2l1::drivers::webgl::blend_func_separate
#define glBlendEquation ::eka2l1::drivers::webgl::blend_equation
#define glBlendEquationSeparate ::eka2l1::drivers::webgl::blend_equation_separate
#define glScissor ::eka2l1::drivers::webgl::scissor
#define glActiveTexture ::eka2l1::drivers::webgl::active_texture
#define glColorMask ::eka2l1::drivers::webgl::color_mask
#define glPixelStorei ::eka2l1::drivers::webgl::pixel_storei
#define glGetIntegerv ::eka2l1::drivers::webgl::get_integerv
#define glGetBooleanv ::eka2l1::drivers::webgl::get_booleanv
