#include "internal.h"

/**
 * Tell whether c separates the numbers of a coords attribute.
 * @param c (char)
 * @return (bool)
 */
static bool coord_sep(char c) { return c && strchr(" \t\n\f\r,;", c); }

/**
 * Read the numbers of a coords attribute, by HTML's rules for a list of floating-point numbers.
 * @param s (Str)
 * @param out (f32*)
 * @param max (size_t)
 * @return (size_t) how many were written
 */
static size_t read_coords(Str s, f32* out, size_t max) {
    size_t n = 0, i = 0;
    while (i < s.n && coord_sep(s.p[i]))
        i++;
    while (i < s.n && n < max) {
        while (i < s.n && !coord_sep(s.p[i]) && !ch_digit((u8)s.p[i]) && s.p[i] != '-' &&
               s.p[i] != '.')
            i++;
        char b[32];
        size_t l = 0;
        for (; i < s.n && !coord_sep(s.p[i]); i++)
            if (l + 1 < sizeof b)
                b[l++] = s.p[i];
        b[l]     = 0;
        out[n++] = strtof(b, NULL);
        while (i < s.n && coord_sep(s.p[i]))
            i++;
    }
    return n;
}

/**
 * Tell whether a point is in a polygon, by the even-odd rule; its edges count as in.
 * @param k (const f32*) x and y of each corner in turn
 * @param n (size_t) how many corners
 * @param x (f32)
 * @param y (f32)
 * @return (bool)
 */
static bool in_polygon(const f32* k, size_t n, f32 x, f32 y) {
    bool in = false;
    if (n < 3)
        return false;
    for (size_t i = 0, j = n - 1; i < n; j = i++) {
        f32 xi = k[2 * i], yi = k[2 * i + 1], xj = k[2 * j], yj = k[2 * j + 1];
        if ((x - xi) * (yj - yi) == (y - yi) * (xj - xi) && x >= MIN(xi, xj) && x <= MAX(xi, xj) &&
            y >= MIN(yi, yj) && y <= MAX(yi, yj))
            return true;
        if ((yi > y) != (yj > y) && x < (xj - xi) * (y - yi) / (yj - yi) + xi)
            in = !in;
    }
    return in;
}

/**
 * Tell whether a point is in the shape of an area that is not the default one.
 * @param shape (Str)
 * @param coords (Str)
 * @param x (f32)
 * @param y (f32)
 * @return (bool)
 */
static bool in_shape(Str shape, Str coords, f32 x, f32 y) {
    f32 k[256];
    size_t n = read_coords(coords, k, ARRAY_LEN(k));
    if (str_ieq(shape, S("circ")) || str_ieq(shape, S("circle")))
        return n >= 3 && k[2] > 0 &&
               (x - k[0]) * (x - k[0]) + (y - k[1]) * (y - k[1]) <= k[2] * k[2];
    if (str_ieq(shape, S("poly")) || str_ieq(shape, S("polygon")))
        return in_polygon(k, n / 2, x, y);
    return n >= 4 && x >= MIN(k[0], k[2]) && x < MAX(k[0], k[2]) && y >= MIN(k[1], k[3]) &&
           y < MAX(k[1], k[3]);
}

/**
 * Find the map element with a name or id in a tree; NULL when it has none.
 * @param root (Node*)
 * @param name (Str)
 * @return (Element*)
 */
static Element* image_map(Node* root, Str name) {
    for (Node* n = root; n; n = node_next(n, root))
        if (el_is(n, T_map) &&
            (str_eq(el_get((Element*)n, A_name), name) || str_eq(el_get((Element*)n, A_id), name)))
            return (Element*)n;
    return NULL;
}

/**
 * Return the <area> of an image map at x, y in the content box of the image, or NULL.
 * @param img (Element*)
 * @param x (f32)
 * @param y (f32)
 * @return (Element*)
 */
Element* web_area_at(Element* img, f32 x, f32 y) {
    static Atom usemap, coords, shape;
    if (!usemap) {
        usemap = ATOM("usemap");
        coords = ATOM("coords");
        shape  = ATOM("shape");
    }
    Str u       = el_get(img, usemap);
    size_t hash = 0;
    while (hash < u.n && u.p[hash] != '#')
        hash++;
    if (hash + 1 >= u.n)
        return NULL;
    Element* map = image_map(node_root(&img->n), str_sub(u, hash + 1, u.n));
    for (Node* n = map ? map->n.first : NULL; n; n = node_next(n, &map->n)) {
        if (!el_is(n, T_area))
            continue;
        Element* a = (Element*)n;
        Str kind   = el_get(a, shape);
        if (str_ieq(kind, S("default")) || in_shape(kind, el_get(a, coords), x, y))
            return a;
    }
    return NULL;
}
