/*
 * This file is part of the DXX-Rebirth project <https://github.com/dxx-rebirth/dxx-rebirth/>.
 * It is copyright by its individual contributors, as recorded in the
 * project's Git history.  See COPYING.txt at the top level for license
 * terms and a link to the Git history.
 */

/* The window module's conversion from window coordinates to pixels (#43, #48): the seam is
 * the pure conversion, a point and a pixel density in, the pixel the menus hit-test out.
 */

#include "common/sdl/window_coords.h"

#define BOOST_TEST_DYN_LINK
#define BOOST_TEST_MODULE Rebirth window coords
#include <boost/test/unit_test.hpp>

using dcx::sdl::canvas_view;
using dcx::sdl::pixel_point;
using dcx::sdl::window_point;
using dcx::sdl::window_to_canvas;
using dcx::sdl::window_to_pixels;

/* Test that at density 1 a point is its own pixel. */
BOOST_AUTO_TEST_CASE(density_one_keeps_the_point)
{
	BOOST_TEST((window_to_pixels({.x = 17, .y = 230}, 1.f) == pixel_point{.x = 17, .y = 230}));
}

/* Test that on a Retina window, density 2, a point covers two pixels on each axis. */
BOOST_AUTO_TEST_CASE(density_two_doubles_the_point)
{
	BOOST_TEST((window_to_pixels({.x = 10, .y = 20}, 2.f) == pixel_point{.x = 20, .y = 40}));
}

/* Test that on a Retina window the cursor's half points reach every pixel: cut to whole points
 * first, it would only ever land on the even ones.
 */
BOOST_AUTO_TEST_CASE(half_points_reach_the_odd_pixels_at_density_two)
{
	BOOST_TEST((window_to_pixels({.x = 10.5f, .y = 20.75f}, 2.f) == pixel_point{.x = 21, .y = 41}));
}

/* Test that a cursor just left of and above the window is on no pixel of it. */
BOOST_AUTO_TEST_CASE(a_point_outside_the_window_is_not_its_first_pixel)
{
	BOOST_TEST(
	    (window_to_pixels({.x = -0.25f, .y = -0.25f}, 2.f) == pixel_point{.x = -1, .y = -1}));
}

/* Test that a fractional density, 150% on Wayland, lands on the pixel the point starts in. */
BOOST_AUTO_TEST_CASE(fractional_density_lands_on_the_pixel_the_point_starts_in)
{
	BOOST_TEST((window_to_pixels({.x = 3, .y = 5}, 1.5f) == pixel_point{.x = 4, .y = 7}));
}

/* Test that a density SDL could not report (0, its failure value) keeps the point rather than
 * putting the cursor at the corner.
 */
BOOST_AUTO_TEST_CASE(unknown_density_keeps_the_point)
{
	BOOST_TEST((window_to_pixels({.x = 9, .y = 4}, 0.f) == pixel_point{.x = 9, .y = 4}));
}

/* Test that on a canvas of another size than the window, which shows it
 * stretched, the cursor is on the canvas pixel seen under it, up to the last.
 */
BOOST_AUTO_TEST_CASE(a_stretched_canvas_has_the_pixel_seen_under_the_cursor)
{
	const canvas_view stretched{.density = 2.f, .window = {1600, 1200}, .canvas = {1280, 960}};
	BOOST_TEST((window_to_canvas({.x = 400, .y = 300}, stretched) == pixel_point{640, 480}));
	BOOST_TEST((window_to_canvas({.x = 799.5f, .y = 599.5f}, stretched) == pixel_point{1279, 959}));
	BOOST_TEST((window_to_canvas({.x = -0.25f, .y = 0}, stretched) == pixel_point{-1, 0}));
}

/* Test that a canvas that covers the window has the window's own pixels, and
 * so has one beside a window without any (a minimised one).
 */
BOOST_AUTO_TEST_CASE(a_canvas_of_the_windows_size_has_its_pixels)
{
	constexpr window_point p{.x = 3, .y = 5};
	BOOST_TEST(
	    (window_to_canvas(p, {.density = 1.5f, .window = {1201, 901}, .canvas = {1201, 901}}) ==
		 window_to_pixels(p, 1.5f)));
	BOOST_TEST((window_to_canvas(p, {.density = 0.f, .window = {0, 0}, .canvas = {640, 480}}) ==
	            pixel_point{3, 5}));
}
