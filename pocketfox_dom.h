/* SPDX-License-Identifier: MIT
 *
 * PocketFox DOM - engine-neutral HTML5 document tree
 *
 * This header is the ONLY interface the rest of the browser (layout, the CSS
 * cascade, the JavaScript binding layer) may use to reach the document tree.
 * It includes no parser headers. Today the tree is built by lexbor 3.0.1
 * (third_party/lexbor, Apache-2.0); pocketfox_dom.c is the only file that
 * knows that.
 *
 * Plain C99 (gcc 4.0 on Tiger, gcc 4.2 on Leopard). No threads: a PfDoc and
 * all of its nodes must be used from one thread at a time.
 *
 * Ownership rules (read these before writing a JS binding):
 *
 *   - Every node belongs to exactly one PfDoc, from the moment it is created
 *     until pf_dom_free() or pf_node_destroy(). A node removed from the tree
 *     (pf_node_remove) stays valid and can be inserted again. Nothing is
 *     reference counted.
 *   - pf_dom_free() frees every node of the document, attached or detached.
 *   - Strings returned as "const char *" are borrowed: they point into the
 *     tree, are NUL-terminated, and stay valid only until the node or
 *     attribute they came from is changed or destroyed. Copy them if you
 *     keep them.
 *   - Strings returned as "char *" are malloc'd for the caller; release them
 *     with pf_free().
 *   - All text in the tree is valid UTF-8. Text passed in (attribute values,
 *     text content, HTML fragments) should be UTF-8; invalid bytes are
 *     replaced with U+FFFD rather than stored.
 *   - Every node has one opaque "user" pointer for the JS wrapper object. The
 *     DOM never reads or frees it. It is NULL on new nodes and on clones.
 *
 * Functions that take a node of the wrong type (for example an attribute
 * call on a text node) fail softly: they return NULL / 0 / PF_DOM_ERR_TYPE
 * and never crash. NULL node arguments are accepted the same way.
 */

#ifndef POCKETFOX_DOM_H
#define POCKETFOX_DOM_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PfDoc  PfDoc;   /* one parsed document and everything it owns */
typedef struct PfNode PfNode;  /* any node: document, element, text, ...     */
typedef struct PfAttr PfAttr;  /* one attribute of an element                */

/* Node types. The numbers are the DOM Node.nodeType constants. */
typedef enum {
    PF_NODE_UNKNOWN  = 0,
    PF_NODE_ELEMENT  = 1,
    PF_NODE_TEXT     = 3,
    PF_NODE_CDATA    = 4,   /* only inside SVG/MathML content */
    PF_NODE_PI       = 7,
    PF_NODE_COMMENT  = 8,
    PF_NODE_DOCUMENT = 9,
    PF_NODE_DOCTYPE  = 10,
    PF_NODE_FRAGMENT = 11
} PfNodeType;

/* Status codes. 0 is success; everything else is an error. */
typedef enum {
    PF_DOM_OK            = 0,
    PF_DOM_ERR_ARG       = 1,  /* NULL or otherwise unusable argument         */
    PF_DOM_ERR_TYPE      = 2,  /* node is the wrong type for this call        */
    PF_DOM_ERR_HIERARCHY = 3,  /* would make a cycle or an illegal parent/child
                                  pair (JS: HierarchyRequestError)            */
    PF_DOM_ERR_NOT_FOUND = 4,  /* reference node is not a child of the parent
                                  (JS: NotFoundError)                         */
    PF_DOM_ERR_SYNTAX    = 5,  /* bad CSS selector (JS: SyntaxError)          */
    PF_DOM_ERR_MEMORY    = 6,
    PF_DOM_ERR_INTERNAL  = 7,
    PF_DOM_ERR_WRONG_DOC = 8   /* nodes belong to different documents         */
} PfDomStatus;

/* A list of nodes in document order. Free with pf_nodelist_free(). The list
 * is a snapshot: it is not updated when the tree changes. */
typedef struct {
    PfNode **items;
    size_t   count;
} PfNodeList;

/* ---- Document ---------------------------------------------------------- */

/*
 * Parse a complete HTML document. Always builds html/head/body, as a browser
 * does. Returns NULL only when out of memory.
 *
 * The bytes are decoded to UTF-8 first. The encoding is chosen in this order:
 *   1. a byte order mark (UTF-8, UTF-16LE, UTF-16BE),
 *   2. charset_hint - the charset from the HTTP Content-Type header, or NULL,
 *   3. <meta charset> / <meta http-equiv> in the first 1024 bytes,
 *   4. a guess: UTF-8 if the bytes are valid UTF-8, otherwise windows-1252.
 * Supported: UTF-8, UTF-16 (with BOM, or by hint), windows-1252 and its
 * aliases (ISO-8859-1, latin1, US-ASCII, ...). Any other declared charset
 * (Shift_JIS, ISO-8859-2, ...) is NOT decoded: the guess in step 4 is used
 * and pf_dom_charset_unsupported() returns 1.
 *
 * The input buffer is not kept; the caller may free it after the call.
 */
PfDoc *pf_dom_parse(const char *html, size_t len, const char *charset_hint);

/*
 * Same, with options. PF_DOM_PARSE_SCRIPTING sets the HTML "scripting flag":
 * the content of <noscript> is then kept as one text node instead of being
 * parsed into elements, which is what a browser with JavaScript turned on
 * does. pf_dom_parse() leaves it off (right for a browser without JS).
 */
#define PF_DOM_PARSE_SCRIPTING 0x1u
PfDoc *pf_dom_parse_ex(const char *html, size_t len, const char *charset_hint,
                       unsigned flags);

/* Free the document and every node it owns. NULL is allowed. */
void pf_dom_free(PfDoc *doc);

/* The decoder that was used: "utf-8", "utf-16le", "utf-16be" or
 * "windows-1252". */
const char *pf_dom_charset(const PfDoc *doc);

/* 1 if the page declared a charset this build cannot decode. */
int pf_dom_charset_unsupported(const PfDoc *doc);

PfNode *pf_dom_document(PfDoc *doc);  /* the document node (type DOCUMENT)  */
PfNode *pf_dom_root(PfDoc *doc);      /* the <html> element                 */
PfNode *pf_dom_head(PfDoc *doc);      /* the <head> element                 */
PfNode *pf_dom_body(PfDoc *doc);      /* the <body> element (NULL for a
                                         <frameset> page)                   */

/* The document a node belongs to. */
PfDoc *pf_node_doc(const PfNode *node);

/* ---- Tree walking ------------------------------------------------------ */

PfNodeType pf_node_type(const PfNode *node);
PfNode *pf_node_parent(const PfNode *node);
PfNode *pf_node_first_child(const PfNode *node);
PfNode *pf_node_last_child(const PfNode *node);
PfNode *pf_node_next_sibling(const PfNode *node);
PfNode *pf_node_prev_sibling(const PfNode *node);

/*
 * Tag name of an element, lowercase ("td", "font"). NULL for other node
 * types. Borrowed; valid for the life of the document. Elements inside
 * <svg> keep the mixed case HTML5 gives them ("foreignObject").
 */
const char *pf_node_tag(const PfNode *node);

/* 1 if node is an element with this tag (tag must be lowercase). */
int pf_node_is(const PfNode *node, const char *tag);

/* The JS wrapper slot. */
void *pf_node_user(const PfNode *node);
void  pf_node_set_user(PfNode *node, void *user);

/* ---- Attributes -------------------------------------------------------- */

/*
 * Value of an attribute, or NULL when the element does not have it. An
 * attribute with no value (<input disabled>) returns "". Names are matched
 * the HTML way: ASCII case-insensitive. Borrowed. len may be NULL.
 */
const char *pf_attr_get(const PfNode *el, const char *name, size_t *len);
int pf_attr_has(const PfNode *el, const char *name);

/* Add or replace an attribute. value may be NULL (same as ""). A name that
 * is empty or contains whitespace or any of / > < = " ' is refused with
 * PF_DOM_ERR_ARG (JS: InvalidCharacterError). */
PfDomStatus pf_attr_set(PfNode *el, const char *name,
                        const char *value, size_t value_len);

/* Remove an attribute. Removing one that is not there is PF_DOM_OK. */
PfDomStatus pf_attr_remove(PfNode *el, const char *name);

/*
 * Walk the attributes in source order:
 *   for (a = pf_attr_first(el); a != NULL; a = pf_attr_next(a)) ...
 * Do not add or remove attributes of the element while walking.
 */
PfAttr *pf_attr_first(const PfNode *el);
PfAttr *pf_attr_next(const PfAttr *attr);
const char *pf_attr_name(const PfAttr *attr, size_t *len);   /* lowercase */
const char *pf_attr_value(const PfAttr *attr, size_t *len);  /* never NULL */

/* ---- Text -------------------------------------------------------------- */

/*
 * The character data of a text, comment or CDATA node. NULL for other node
 * types. Borrowed. Text nodes hold decoded text: "&amp;" in the source is
 * "&" here.
 */
const char *pf_node_data(const PfNode *node, size_t *len);
PfDomStatus pf_node_set_data(PfNode *node, const char *data, size_t len);

/*
 * DOM textContent: for an element or fragment, the text of all descendant
 * text nodes joined together (comments are skipped; <script> and <style>
 * text IS included, as in a browser). For text and comment nodes, their
 * data. NULL for document and doctype nodes. malloc'd - free with pf_free().
 */
char *pf_node_text_content(const PfNode *node, size_t *len);

/* DOM textContent setter: on an element, replaces all children with one
 * text node (or with nothing when len is 0). The old children are detached,
 * not destroyed: nodes a script still holds stay valid (user slots kept),
 * as in a browser. Their memory returns at pf_dom_free(). */
PfDomStatus pf_node_set_text_content(PfNode *node, const char *text,
                                     size_t len);

/* ---- Creating and moving nodes ----------------------------------------- */

/* New detached nodes. They belong to doc and are freed with it. An HTML
 * element name is lowercased. NULL on error; for pf_dom_create_element that
 * includes a bad name: it must start with an ASCII letter and contain no
 * whitespace or / > < = " ' (JS: InvalidCharacterError). */
PfNode *pf_dom_create_element(PfDoc *doc, const char *tag);
PfNode *pf_dom_create_text(PfDoc *doc, const char *text, size_t len);
PfNode *pf_dom_create_comment(PfDoc *doc, const char *text, size_t len);
PfNode *pf_dom_create_fragment(PfDoc *doc);

/*
 * DOM appendChild / insertBefore. If child is already in the tree it is
 * moved. If child is a fragment its children are moved and the fragment is
 * left empty. ref == NULL in pf_node_insert_before means "append".
 * Checked the way the DOM standard says: no cycles, only legal parent/child
 * types, ref must be a child of parent.
 */
PfDomStatus pf_node_append_child(PfNode *parent, PfNode *child);
PfDomStatus pf_node_insert_before(PfNode *parent, PfNode *child, PfNode *ref);

/* DOM removeChild. The child (with its subtree) is detached, not freed. */
PfDomStatus pf_node_remove_child(PfNode *parent, PfNode *child);

/* Detach a node from its parent (DOM ChildNode.remove). No-op when it has
 * no parent. */
void pf_node_remove(PfNode *node);

/* Detach a node and free it and its whole subtree now. The pointers become
 * invalid. Only needed to give memory back before pf_dom_free(), for example
 * when the JS garbage collector drops a detached subtree. The document node
 * cannot be destroyed this way. */
void pf_node_destroy(PfNode *node);

/* DOM cloneNode. The copy is detached; its user slots are NULL. */
PfNode *pf_node_clone(const PfNode *node, int deep);

/* ---- HTML in and out --------------------------------------------------- */

/*
 * DOM innerHTML setter: parse html as a fragment in the context of this
 * element (so "<td>x" set on a <tr> makes a cell, and markup set on a
 * <script> or <textarea> becomes text) and replace the element's children
 * with the result. The old children are detached, not destroyed, exactly
 * as for pf_node_set_text_content().
 */
PfDomStatus pf_node_set_inner_html(PfNode *el, const char *html, size_t len);

/* Serialize to HTML the way a browser's innerHTML / outerHTML getters do.
 * malloc'd, NUL-terminated - free with pf_free(). NULL on error.
 * pf_node_outer_html on the document node gives the whole page, doctype
 * included. */
char *pf_node_inner_html(const PfNode *node, size_t *len);
char *pf_node_outer_html(const PfNode *node, size_t *len);

/* ---- Lookup ------------------------------------------------------------ */

/* First element in document order whose id attribute equals id, or NULL.
 * This walks the tree (there is no id index yet). */
PfNode *pf_dom_get_element_by_id(PfDoc *doc, const char *id);

/*
 * All descendant elements of root with this tag, in document order. tag is
 * matched case-insensitively; "*" matches every element. root may be the
 * document node. Returns NULL only when out of memory or on a bad argument;
 * "nothing found" is a list with count 0.
 */
PfNodeList *pf_node_get_elements_by_tag(PfNode *root, const char *tag);

/*
 * CSS selectors (Selectors Level 4 as far as lexbor implements it: type,
 * #id, .class, [attr] forms, the four combinators, :not(), :is(), :where(),
 * :has(), :nth-child() and the other structural pseudo-classes).
 * Only descendants of root are searched, never root itself.
 *
 * pf_node_query_selector: *out is the first match in document order, or
 * NULL when nothing matches (that is still PF_DOM_OK).
 * pf_node_query_selector_all: *out is a new list, document order, no
 * duplicates.
 * pf_node_matches: *out is 1 when the element itself matches.
 * A selector that does not parse gives PF_DOM_ERR_SYNTAX.
 */
PfDomStatus pf_node_query_selector(PfNode *root, const char *selector,
                                   PfNode **out);
PfDomStatus pf_node_query_selector_all(PfNode *root, const char *selector,
                                       PfNodeList **out);
PfDomStatus pf_node_matches(PfNode *el, const char *selector, int *out);

void pf_nodelist_free(PfNodeList *list);

/* ---- Misc -------------------------------------------------------------- */

/* Free a "char *" returned by this API. NULL is allowed. */
void pf_free(void *p);

/* Short English name for a status code, for logs. */
const char *pf_dom_status_str(PfDomStatus st);

/* Name and version of the parser behind this API, e.g. "lexbor 3.0.1". */
const char *pf_dom_engine(void);

#ifdef __cplusplus
}
#endif

#endif /* POCKETFOX_DOM_H */
