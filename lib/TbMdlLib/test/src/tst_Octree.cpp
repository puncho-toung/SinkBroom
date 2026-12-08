/*
 Copyright (C) 2010 Kristian Duske

 This file is part of TrenchBroom.

 TrenchBroom is free software: you can redistribute it and/or modify
 it under the terms of the GNU General Public License as published by
 the Free Software Foundation, either version 3 of the License, or
 (at your option) any later version.

 TrenchBroom is distributed in the hope that it will be useful,
 but WITHOUT ANY WARRANTY; without even the implied warranty of
 MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 GNU General Public License for more details.

 You should have received a copy of the GNU General Public License
 along with TrenchBroom. If not, see <http://www.gnu.org/licenses/>.
 */

#include "mdl/CatchConfig.h"
#include "mdl/NodeTree.h"
#include "mdl/Octree.h"

#include <algorithm>
#include <cstdint>
#include <random>
#include <vector>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

namespace tb::mdl
{
namespace detail
{
TEST_CASE("node_address")
{
  SECTION("min")
  {
    CHECK(node_address{1, 2, 3, 0}.min() == vm::vec<int, 3>{1, 2, 3});
    CHECK(node_address{0, 2, 4, 1}.min() == vm::vec<int, 3>{0, 2, 4});
    CHECK(node_address{-2, -2, -2, 2}.min() == vm::vec<int, 3>{-2, -2, -2});
  }

  SECTION("max")
  {
    CHECK(node_address{1, 2, 3, 0}.max() == vm::vec<int, 3>{2, 3, 4});
    CHECK(node_address{0, 2, 4, 1}.max() == vm::vec<int, 3>{2, 4, 6});
    CHECK(node_address{0, 4, 8, 2}.max() == vm::vec<int, 3>{4, 8, 12});
    CHECK(node_address{-2, -2, -2, 2}.max() == vm::vec<int, 3>{2, 2, 2});
  }

  SECTION("contains")
  {
    CHECK(node_address{0, 0, 0, 0}.contains({0, 0, 0, 0}));
    CHECK(node_address{0, 0, 0, 1}.contains({0, 0, 0, 0}));
    CHECK(node_address{0, 0, 0, 2}.contains({0, 0, 0, 0}));
    CHECK(node_address{0, 0, 0, 2}.contains({0, 0, 0, 1}));
    CHECK(node_address{0, 0, 0, 2}.contains({0, 0, 0, 2}));
    CHECK(node_address{0, 0, 0, 2}.contains({0, 0, 0, 1}));
    CHECK(node_address{0, 0, 0, 2}.contains({2, 2, 2, 1}));
    CHECK(node_address{-4, -4, -4, 2}.contains({-2, -2, -2, 1}));

    CHECK(!node_address{0, 0, 0, 0}.contains({0, 0, 0, 1}));
    CHECK(!node_address{0, 0, 0, 2}.contains({2, 2, 4, 1}));
    CHECK(!node_address{0, 0, 0, 2}.contains({4, 0, 0, 2}));
    CHECK(!node_address{0, 0, 0, 2}.contains({0, 0, 0, 3}));

    CHECK(!node_address{0, 0, 0, 1}.contains({0, 3, 0, 0}));
  }

  SECTION("to_bounds")
  {
    CHECK(
      node_address{0, 0, 0, 0}.to_bounds(16.0) == vm::bbox3d{{0, 0, 0}, {16, 16, 16}});
    CHECK(
      node_address{0, 0, 0, 1}.to_bounds(16.0) == vm::bbox3d{{0, 0, 0}, {32, 32, 32}});
    CHECK(
      node_address{-2, 2, 4, 1}.to_bounds(16.0)
      == vm::bbox3d{{-32, 32, 64}, {0, 64, 96}});
  }

  SECTION("get_address")
  {
    CHECK(get_address({0, 0, 0}, 16.0) == node_address{0, 0, 0, 0});
    CHECK(get_address({8, 8, 8}, 16.0) == node_address{0, 0, 0, 0});
    CHECK(get_address({16, 0, 0}, 16.0) == node_address{1, 0, 0, 0});
    CHECK(get_address({16, 16, 16}, 16.0) == node_address{1, 1, 1, 0});

    CHECK(get_address({-1, -1, -1}, 16.0) == node_address{-1, -1, -1, 0});
    CHECK(get_address({-16, -16, -16}, 16.0) == node_address{-1, -1, -1, 0});
    CHECK(get_address({-17, -16, -16}, 16.0) == node_address{-2, -1, -1, 0});
  }

  SECTION("get_parent")
  {
    CHECK(get_parent({0, 0, 0, 0}) == node_address{0, 0, 0, 1});
    CHECK(get_parent({0, 0, 0, 1}) == node_address{0, 0, 0, 2});
    CHECK(get_parent({2, 0, 0, 1}) == node_address{0, 0, 0, 2});

    CHECK(get_parent({0, 0, 0, 0}) == node_address{0, 0, 0, 1});
    CHECK(get_parent({0, 0, 1, 0}) == node_address{0, 0, 0, 1});
    CHECK(get_parent({0, 1, 0, 0}) == node_address{0, 0, 0, 1});
    CHECK(get_parent({0, 1, 1, 0}) == node_address{0, 0, 0, 1});
    CHECK(get_parent({1, 0, 0, 0}) == node_address{0, 0, 0, 1});
    CHECK(get_parent({1, 0, 1, 0}) == node_address{0, 0, 0, 1});
    CHECK(get_parent({1, 1, 0, 0}) == node_address{0, 0, 0, 1});
    CHECK(get_parent({1, 1, 1, 0}) == node_address{0, 0, 0, 1});

    CHECK(get_parent({2, 2, 2, 0}) == node_address{2, 2, 2, 1});
    CHECK(get_parent({2, 2, 3, 0}) == node_address{2, 2, 2, 1});
    CHECK(get_parent({2, 3, 2, 0}) == node_address{2, 2, 2, 1});
    CHECK(get_parent({2, 3, 3, 0}) == node_address{2, 2, 2, 1});
    CHECK(get_parent({3, 2, 2, 0}) == node_address{2, 2, 2, 1});
    CHECK(get_parent({3, 2, 3, 0}) == node_address{2, 2, 2, 1});
    CHECK(get_parent({3, 3, 2, 0}) == node_address{2, 2, 2, 1});
    CHECK(get_parent({3, 3, 3, 0}) == node_address{2, 2, 2, 1});

    CHECK(get_parent({-1, -1, -1, 0}) == node_address{-2, -2, -2, 1});
    CHECK(get_parent({-1, -1, -2, 0}) == node_address{-2, -2, -2, 1});
    CHECK(get_parent({-1, -2, -1, 0}) == node_address{-2, -2, -2, 1});
    CHECK(get_parent({-1, -2, -2, 0}) == node_address{-2, -2, -2, 1});
    CHECK(get_parent({-2, -1, -1, 0}) == node_address{-2, -2, -2, 1});
    CHECK(get_parent({-2, -1, -2, 0}) == node_address{-2, -2, -2, 1});
    CHECK(get_parent({-2, -2, -1, 0}) == node_address{-2, -2, -2, 1});
    CHECK(get_parent({-2, -2, -2, 0}) == node_address{-2, -2, -2, 1});

    CHECK(get_parent({-3, -3, -3, 0}) == node_address{-4, -4, -4, 1});
    CHECK(get_parent({-3, -3, -4, 0}) == node_address{-4, -4, -4, 1});
    CHECK(get_parent({-3, -4, -3, 0}) == node_address{-4, -4, -4, 1});
    CHECK(get_parent({-3, -4, -4, 0}) == node_address{-4, -4, -4, 1});
    CHECK(get_parent({-4, -3, -3, 0}) == node_address{-4, -4, -4, 1});
    CHECK(get_parent({-4, -3, -4, 0}) == node_address{-4, -4, -4, 1});
    CHECK(get_parent({-4, -4, -3, 0}) == node_address{-4, -4, -4, 1});
    CHECK(get_parent({-3, -3, -3, 0}) == node_address{-4, -4, -4, 1});

    CHECK(get_parent({-4, 0, 2, 1}) == node_address{-4, 0, 0, 2});
    CHECK(get_parent({-2, 0, -2, 1}) == node_address{-4, 0, -4, 2});
  }

  SECTION("get_quadrant")
  {
    CHECK(get_quadrant({-4, -4, -4, 3}, {-1, -1, -1, 1}) == std::nullopt);

    CHECK(get_quadrant({-1, -1, -1, 1}, {-1, -1, -1, 0}) == 0);
    CHECK(get_quadrant({-1, -1, -1, 1}, {0, -1, -1, 0}) == 1);
    CHECK(get_quadrant({-1, -1, -1, 1}, {-1, 0, -1, 0}) == 2);
    CHECK(get_quadrant({-1, -1, -1, 1}, {0, 0, -1, 0}) == 3);
    CHECK(get_quadrant({-1, -1, -1, 1}, {-1, -1, 0, 0}) == 4);
    CHECK(get_quadrant({-1, -1, -1, 1}, {0, -1, 0, 0}) == 5);
    CHECK(get_quadrant({-1, -1, -1, 1}, {-1, 0, 0, 0}) == 6);
    CHECK(get_quadrant({-1, -1, -1, 1}, {0, 0, 0, 0}) == 7);

    CHECK(get_quadrant({-2, -2, -2, 2}, {-1, -1, -1, 0}) == 0);
    CHECK(get_quadrant({-2, -2, -2, 2}, {-2, -2, -2, 0}) == 0);
    CHECK(get_quadrant({-2, -2, -2, 2}, {0, -1, -1, 0}) == 1);
    CHECK(get_quadrant({-2, -2, -2, 2}, {-1, 0, -1, 0}) == 2);
    CHECK(get_quadrant({-2, -2, -2, 2}, {0, 0, -1, 0}) == 3);
    CHECK(get_quadrant({-2, -2, -2, 2}, {-1, -1, 0, 0}) == 4);
    CHECK(get_quadrant({-2, -2, -2, 2}, {0, -1, 0, 0}) == 5);
    CHECK(get_quadrant({-2, -2, -2, 2}, {-1, 0, 0, 0}) == 6);
    CHECK(get_quadrant({-2, -2, -2, 2}, {0, 0, 0, 0}) == 7);
    CHECK(get_quadrant({-2, -2, -2, 2}, {1, 1, 1, 0}) == 7);

    CHECK(get_quadrant({0, 0, 0, 1}, {0, 0, 0, 0}) == 0);
    CHECK(get_quadrant({0, 0, 0, 1}, {1, 1, 1, 0}) == 7);

    CHECK(get_quadrant({2, 2, 2, 1}, {2, 2, 2, 0}) == 0);
    CHECK(get_quadrant({2, 2, 2, 1}, {3, 3, 3, 0}) == 7);
  }

  SECTION("get_child")
  {
    CHECK(get_child({-2, -2, -2, 2}, 0) == node_address{-2, -2, -2, 1});
    CHECK(get_child({-2, -2, -2, 2}, 1) == node_address{0, -2, -2, 1});
    CHECK(get_child({-2, -2, -2, 2}, 2) == node_address{-2, 0, -2, 1});
    CHECK(get_child({-2, -2, -2, 2}, 3) == node_address{0, 0, -2, 1});
    CHECK(get_child({-2, -2, -2, 2}, 4) == node_address{-2, -2, 0, 1});
    CHECK(get_child({-2, -2, -2, 2}, 5) == node_address{0, -2, 0, 1});
    CHECK(get_child({-2, -2, -2, 2}, 6) == node_address{-2, 0, 0, 1});
    CHECK(get_child({-2, -2, -2, 2}, 7) == node_address{0, 0, 0, 1});

    CHECK(get_child({0, 0, 0, 2}, 0) == node_address{0, 0, 0, 1});
    CHECK(get_child({0, 0, 0, 2}, 1) == node_address{2, 0, 0, 1});
    CHECK(get_child({0, 0, 0, 2}, 2) == node_address{0, 2, 0, 1});
    CHECK(get_child({0, 0, 0, 2}, 3) == node_address{2, 2, 0, 1});
    CHECK(get_child({0, 0, 0, 2}, 4) == node_address{0, 0, 2, 1});
    CHECK(get_child({0, 0, 0, 2}, 5) == node_address{2, 0, 2, 1});
    CHECK(get_child({0, 0, 0, 2}, 6) == node_address{0, 2, 2, 1});
    CHECK(get_child({0, 0, 0, 2}, 7) == node_address{2, 2, 2, 1});

    CHECK(get_child({-4, -4, -4, 2}, 0) == node_address{-4, -4, -4, 1});
    CHECK(get_child({-4, -4, -4, 2}, 1) == node_address{-2, -4, -4, 1});
    CHECK(get_child({-4, -4, -4, 2}, 2) == node_address{-4, -2, -4, 1});
    CHECK(get_child({-4, -4, -4, 2}, 3) == node_address{-2, -2, -4, 1});
    CHECK(get_child({-4, -4, -4, 2}, 4) == node_address{-4, -4, -2, 1});
    CHECK(get_child({-4, -4, -4, 2}, 5) == node_address{-2, -4, -2, 1});
    CHECK(get_child({-4, -4, -4, 2}, 6) == node_address{-4, -2, -2, 1});
    CHECK(get_child({-4, -4, -4, 2}, 7) == node_address{-2, -2, -2, 1});
  }

  SECTION("is_root")
  {
    CHECK(is_root({-1, -1, -1, 1}));
    CHECK(is_root({-2, -2, -2, 2}));

    CHECK(!is_root({0, 0, 0, 0}));
    CHECK(!is_root({1, 2, 3, 0}));
  }

  SECTION("get_root")
  {
    CHECK(get_root({0, 0, 0, 0}) == node_address{-2, -2, -2, 2});
    CHECK(get_root({0, 0, 0, 1}) == node_address{-4, -4, -4, 3});
    CHECK(get_root({2, 2, 2, 1}) == node_address{-4, -4, -4, 3});
    CHECK(get_root({-1, -1, -1, 0}) == node_address{-2, -2, -2, 2});
    CHECK(get_root({-2, -2, -2, 0}) == node_address{-2, -2, -2, 2});
    CHECK(get_root({-3, -3, -3, 0}) == node_address{-4, -4, -4, 3});
    CHECK(get_root({-4, 0, 2, 1}) == node_address{-4, -4, -4, 3});
    CHECK(get_root({-3, 9, 0, 0}) == node_address{-16, -16, -16, 5});
  }

  SECTION("get_container")
  {
    CHECK(get_container({{2, 2, 2}, {6, 6, 6}}, 32.0) == node_address{0, 0, 0, 0});
    CHECK(
      get_container({{-4, -4, -4}, {-2, -2, -2}}, 32.0) == node_address{-1, -1, -1, 0});
    CHECK(get_container({{42, 42, 42}, {46, 46, 46}}, 32.0) == node_address{1, 1, 1, 0});

    CHECK(get_container({{-6, -6, -6}, {2, 2, 2}}, 32.0) == node_address{-1, -1, -1, 1});
    CHECK(get_container({{-2, -2, -2}, {2, 2, 2}}, 32.0) == node_address{-1, -1, -1, 1});
    CHECK(get_container({{-2, 2, 2}, {2, 4, 4}}, 32.0) == node_address{-1, -1, -1, 1});
    CHECK(
      get_container({{-42, -42, -42}, {2, 2, 2}}, 32.0) == node_address{-2, -2, -2, 2});
  }
}
} // namespace detail

using tree = octree<double, int>;
using node = tree::node;
using leaf_node = tree::leaf_node;
using inner_node = tree::inner_node;

TEST_CASE("octree")
{
  SECTION("insert")
  {
    auto tree = octree<double, int>{32.0};

    SECTION("inserting into root node")
    {
      CHECK(tree.insert({{-2, 0, 0}, {5, 3, 6}}, 1));
      CHECK(tree == octree<double, int>{32.0, leaf_node{{-1, -1, -1, 1}, {1}}});

      CHECK(tree.insert({{-32, -32, -32}, {32, 32, 32}}, 2));
      CHECK(tree == octree<double, int>{32.0, leaf_node{{-1, -1, -1, 1}, {1, 2}}});

      CHECK(tree.insert({{-33, -32, -32}, {32, 32, 32}}, 3));
      CHECK(tree == octree<double, int>{32.0, leaf_node{{-2, -2, -2, 2}, {1, 2, 3}}});
    }


    SECTION("expanding root node")
    {
      CHECK(tree.insert({{16, 16, -16}, {17, 17, -15}}, 1));
      CHECK(
        tree
        == octree<double, int>{
          32.0,
          inner_node{
            {-2, -2, -2, 2},
            {},
            kdl::vec_from(
              node{leaf_node{{-2, -2, -2, 1}, {}}},
              node{leaf_node{{0, -2, -2, 1}, {}}},
              node{leaf_node{{-2, 0, -2, 1}, {}}},
              node{leaf_node{{0, 0, -1, 0}, {1}}},
              node{leaf_node{{-2, -2, 0, 1}, {}}},
              node{leaf_node{{0, -2, 0, 1}, {}}},
              node{leaf_node{{-2, 0, 0, 1}, {}}},
              node{leaf_node{{0, 0, 0, 1}, {}}})}});

      CHECK(tree.insert({{-120, 130, -48}, {-116, 140, -40}}, 2));
    }


    SECTION("inserting into quadrants")
    {
      SECTION("inserting skips unnecessary inner nodes")
      {
        CHECK(tree.insert({{2, 2, 2}, {3, 3, 3}}, 1));
        CHECK(
          tree
          == octree<double, int>{
            32.0,
            inner_node{
              {-2, -2, -2, 2},
              {},
              kdl::vec_from(
                node{leaf_node{{-2, -2, -2, 1}, {}}},
                node{leaf_node{{0, -2, -2, 1}, {}}},
                node{leaf_node{{-2, 0, -2, 1}, {}}},
                node{leaf_node{{0, 0, -2, 1}, {}}},
                node{leaf_node{{-2, -2, 0, 1}, {}}},
                node{leaf_node{{0, -2, 0, 1}, {}}},
                node{leaf_node{{-2, 0, 0, 1}, {}}},
                node{leaf_node{{0, 0, 0, 0}, {1}}})}});

        CHECK(tree.insert({{3, 3, 3}, {4, 4, 4}}, 2));
        CHECK(
          tree
          == octree<double, int>{
            32.0,
            inner_node{
              {-2, -2, -2, 2},
              {},
              kdl::vec_from(
                node{leaf_node{{-2, -2, -2, 1}, {}}},
                node{leaf_node{{0, -2, -2, 1}, {}}},
                node{leaf_node{{-2, 0, -2, 1}, {}}},
                node{leaf_node{{0, 0, -2, 1}, {}}},
                node{leaf_node{{-2, -2, 0, 1}, {}}},
                node{leaf_node{{0, -2, 0, 1}, {}}},
                node{leaf_node{{-2, 0, 0, 1}, {}}},
                node{leaf_node{{0, 0, 0, 0}, {1, 2}}})}});

        SECTION("skipped inner nodes are created as needed")
        {
          SECTION("when inserting into quadrant 7 of skipped node")
          {
            CHECK(tree.insert({{33, 33, 33}, {34, 34, 34}}, 3));
            CHECK(
              tree
              == octree<double, int>{
                32.0,
                inner_node{
                  {-2, -2, -2, 2},
                  {},
                  kdl::vec_from(
                    node{leaf_node{{-2, -2, -2, 1}, {}}},
                    node{leaf_node{{0, -2, -2, 1}, {}}},
                    node{leaf_node{{-2, 0, -2, 1}, {}}},
                    node{leaf_node{{0, 0, -2, 1}, {}}},
                    node{leaf_node{{-2, -2, 0, 1}, {}}},
                    node{leaf_node{{0, -2, 0, 1}, {}}},
                    node{leaf_node{{-2, 0, 0, 1}, {}}},
                    node{inner_node{
                      {0, 0, 0, 1},
                      {},
                      kdl::vec_from(
                        node{leaf_node{{0, 0, 0, 0}, {1, 2}}},
                        node{leaf_node{{1, 0, 0, 0}, {}}},
                        node{leaf_node{{0, 1, 0, 0}, {}}},
                        node{leaf_node{{1, 1, 0, 0}, {}}},
                        node{leaf_node{{0, 0, 1, 0}, {}}},
                        node{leaf_node{{1, 0, 1, 0}, {}}},
                        node{leaf_node{{0, 1, 1, 0}, {}}},
                        node{leaf_node{{1, 1, 1, 0}, {3}}})}})}});
          }

          SECTION("when inserting into quadrant 1 of skipped node")
          {
            CHECK(tree.insert({{33, 3, 3}, {34, 4, 4}}, 3));
            CHECK(
              tree
              == octree<double, int>{
                32.0,
                inner_node{
                  {-2, -2, -2, 2},
                  {},
                  kdl::vec_from(
                    node{leaf_node{{-2, -2, -2, 1}, {}}},
                    node{leaf_node{{0, -2, -2, 1}, {}}},
                    node{leaf_node{{-2, 0, -2, 1}, {}}},
                    node{leaf_node{{0, 0, -2, 1}, {}}},
                    node{leaf_node{{-2, -2, 0, 1}, {}}},
                    node{leaf_node{{0, -2, 0, 1}, {}}},
                    node{leaf_node{{-2, 0, 0, 1}, {}}},
                    node{inner_node{
                      {0, 0, 0, 1},
                      {},
                      kdl::vec_from(
                        node{leaf_node{{0, 0, 0, 0}, {1, 2}}},
                        node{leaf_node{{1, 0, 0, 0}, {3}}},
                        node{leaf_node{{0, 1, 0, 0}, {}}},
                        node{leaf_node{{1, 1, 0, 0}, {}}},
                        node{leaf_node{{0, 0, 1, 0}, {}}},
                        node{leaf_node{{1, 0, 1, 0}, {}}},
                        node{leaf_node{{0, 1, 1, 0}, {}}},
                        node{leaf_node{{1, 1, 1, 0}, {}}})}})}});
          }
          SECTION("when inserting into skipped node directly")
          {
            CHECK(tree.insert({{31, 31, 31}, {34, 34, 34}}, 3));
            CHECK(
              tree
              == octree<double, int>{
                32.0,
                inner_node{
                  {-2, -2, -2, 2},
                  {},
                  kdl::vec_from(
                    node{leaf_node{{-2, -2, -2, 1}, {}}},
                    node{leaf_node{{0, -2, -2, 1}, {}}},
                    node{leaf_node{{-2, 0, -2, 1}, {}}},
                    node{leaf_node{{0, 0, -2, 1}, {}}},
                    node{leaf_node{{-2, -2, 0, 1}, {}}},
                    node{leaf_node{{0, -2, 0, 1}, {}}},
                    node{leaf_node{{-2, 0, 0, 1}, {}}},
                    node{inner_node{
                      {0, 0, 0, 1},
                      {3},
                      kdl::vec_from(
                        node{leaf_node{{0, 0, 0, 0}, {1, 2}}},
                        node{leaf_node{{1, 0, 0, 0}, {}}},
                        node{leaf_node{{0, 1, 0, 0}, {}}},
                        node{leaf_node{{1, 1, 0, 0}, {}}},
                        node{leaf_node{{0, 0, 1, 0}, {}}},
                        node{leaf_node{{1, 0, 1, 0}, {}}},
                        node{leaf_node{{0, 1, 1, 0}, {}}},
                        node{leaf_node{{1, 1, 1, 0}, {}}})}})}});
          }
        }
      }
    }

    SECTION("duplicate")
    {
      REQUIRE(tree.insert(vm::bbox3d{{0, 0, 0}, {2, 1, 1}}, 1));
      REQUIRE(tree.contains(1));

      CHECK(!tree.insert(vm::bbox3d{{0, 0, 0}, {2, 1, 1}}, 1));

      CHECK(tree.contains(1));
      CHECK(!tree.empty());
    }
  }

  SECTION("remove")
  {
    auto tree = octree<double, int>{
      32.0,
      inner_node{
        {-2, -2, -2, 2},
        {},
        kdl::vec_from(
          node{leaf_node{{-2, -2, -2, 1}, {}}},
          node{leaf_node{{0, -2, -2, 1}, {}}},
          node{leaf_node{{-2, 0, -2, 1}, {}}},
          node{leaf_node{{0, 0, -2, 1}, {}}},
          node{leaf_node{{-2, -2, 0, 1}, {}}},
          node{leaf_node{{0, -2, 0, 1}, {}}},
          node{leaf_node{{-2, 0, 0, 1}, {}}},
          node{inner_node{
            {0, 0, 0, 1},
            {3},
            kdl::vec_from(
              node{leaf_node{{0, 0, 0, 0}, {1, 2}}},
              node{leaf_node{{1, 0, 0, 0}, {}}},
              node{leaf_node{{0, 1, 0, 0}, {}}},
              node{leaf_node{{1, 1, 0, 0}, {}}},
              node{leaf_node{{0, 0, 1, 0}, {}}},
              node{leaf_node{{1, 0, 1, 0}, {}}},
              node{leaf_node{{0, 1, 1, 0}, {}}},
              node{leaf_node{{1, 1, 1, 0}, {}}})}})}};

    SECTION("remove in insertion order")
    {
      tree.remove(1);
      CHECK(
        tree
        == octree<double, int>{
          32.0,
          inner_node{
            {-2, -2, -2, 2},
            {},
            kdl::vec_from(
              node{leaf_node{{-2, -2, -2, 1}, {}}},
              node{leaf_node{{0, -2, -2, 1}, {}}},
              node{leaf_node{{-2, 0, -2, 1}, {}}},
              node{leaf_node{{0, 0, -2, 1}, {}}},
              node{leaf_node{{-2, -2, 0, 1}, {}}},
              node{leaf_node{{0, -2, 0, 1}, {}}},
              node{leaf_node{{-2, 0, 0, 1}, {}}},
              node{inner_node{
                {0, 0, 0, 1},
                {3},
                kdl::vec_from(
                  node{leaf_node{{0, 0, 0, 0}, {2}}},
                  node{leaf_node{{1, 0, 0, 0}, {}}},
                  node{leaf_node{{0, 1, 0, 0}, {}}},
                  node{leaf_node{{1, 1, 0, 0}, {}}},
                  node{leaf_node{{0, 0, 1, 0}, {}}},
                  node{leaf_node{{1, 0, 1, 0}, {}}},
                  node{leaf_node{{0, 1, 1, 0}, {}}},
                  node{leaf_node{{1, 1, 1, 0}, {}}})}})}});

      tree.remove(2);
      CHECK(
        tree
        == octree<double, int>{
          32.0,
          inner_node{
            {-2, -2, -2, 2},
            {},
            kdl::vec_from(
              node{leaf_node{{-2, -2, -2, 1}, {}}},
              node{leaf_node{{0, -2, -2, 1}, {}}},
              node{leaf_node{{-2, 0, -2, 1}, {}}},
              node{leaf_node{{0, 0, -2, 1}, {}}},
              node{leaf_node{{-2, -2, 0, 1}, {}}},
              node{leaf_node{{0, -2, 0, 1}, {}}},
              node{leaf_node{{-2, 0, 0, 1}, {}}},
              node{leaf_node{{0, 0, 0, 1}, {3}}})}});

      tree.remove(3);
      CHECK(tree == octree<double, int>{32.0});
    }

    SECTION("remove in inverse insertion order")
    {
      tree.remove(3);
      CHECK(
        tree
        == octree<double, int>{
          32.0,
          inner_node{
            {-2, -2, -2, 2},
            {},
            kdl::vec_from(
              node{leaf_node{{-2, -2, -2, 1}, {}}},
              node{leaf_node{{0, -2, -2, 1}, {}}},
              node{leaf_node{{-2, 0, -2, 1}, {}}},
              node{leaf_node{{0, 0, -2, 1}, {}}},
              node{leaf_node{{-2, -2, 0, 1}, {}}},
              node{leaf_node{{0, -2, 0, 1}, {}}},
              node{leaf_node{{-2, 0, 0, 1}, {}}},
              node{leaf_node{{0, 0, 0, 0}, {1, 2}}})}});

      tree.remove(2);
      CHECK(
        tree
        == octree<double, int>{
          32.0,
          inner_node{
            {-2, -2, -2, 2},
            {},
            kdl::vec_from(
              node{leaf_node{{-2, -2, -2, 1}, {}}},
              node{leaf_node{{0, -2, -2, 1}, {}}},
              node{leaf_node{{-2, 0, -2, 1}, {}}},
              node{leaf_node{{0, 0, -2, 1}, {}}},
              node{leaf_node{{-2, -2, 0, 1}, {}}},
              node{leaf_node{{0, -2, 0, 1}, {}}},
              node{leaf_node{{-2, 0, 0, 1}, {}}},
              node{leaf_node{{0, 0, 0, 0}, {1}}})}});

      tree.remove(1);
      CHECK(tree == octree<double, int>{32.0});
    }
  }

  SECTION("contains")
  {
    auto tree = octree<double, int>{32.0};

    CHECK(!tree.contains(0));
    CHECK(!tree.contains(1));
    CHECK(!tree.contains(2));
    CHECK(!tree.contains(3));

    REQUIRE(tree.insert(vm::bbox3d{{0, 0, 0}, {16, 16, 16}}, 1));
    REQUIRE(tree.insert(vm::bbox3d{{16, 16, 16}, {32, 32, 32}}, 2));
    REQUIRE(tree.insert(vm::bbox3d{{-16, -16, -16}, {0, 0, 0}}, 3));

    CHECK(!tree.contains(0));
    CHECK(tree.contains(1));
    CHECK(tree.contains(2));
    CHECK(tree.contains(3));
  }

  SECTION("find_intersectors")
  {
    SECTION("ray")
    {
      auto tree = octree<double, int>{32.0};

      SECTION("empty tree")
      {
        CHECK(tree.find_intersectors(vm::ray3d{{0, 0, 0}, {1, 0, 0}}).empty());
      }

      SECTION("single node")
      {
        REQUIRE(tree.insert({{32, 32, 32}, {64, 64, 64}}, 1));
        REQUIRE(
          tree
          == octree<double, int>{
            32.0,
            inner_node{
              {-2, -2, -2, 2},
              {},
              kdl::vec_from(
                node{leaf_node{{-2, -2, -2, 1}, {}}},
                node{leaf_node{{0, -2, -2, 1}, {}}},
                node{leaf_node{{-2, 0, -2, 1}, {}}},
                node{leaf_node{{0, 0, -2, 1}, {}}},
                node{leaf_node{{-2, -2, 0, 1}, {}}},
                node{leaf_node{{0, -2, 0, 1}, {}}},
                node{leaf_node{{-2, 0, 0, 1}, {}}},
                node{leaf_node{{1, 1, 1, 0}, {1}}})}});

        // the leaf that contains the data does not contain the ray origin
        CHECK(tree.find_intersectors(vm::ray3d{{48, 48, 0}, {0, 0, -1}}).empty());

        // the leaf that contains the data contains the ray origin
        CHECK(
          tree.find_intersectors(vm::ray3d{{48, 48, 48}, {0, 0, -1}})
          == std::vector<int>{1});

        // the leaf that contains the data is hit by the ray
        CHECK(
          tree.find_intersectors(vm::ray3d{{48, 48, 0}, {0, 0, 1}})
          == std::vector<int>{1});
      }
    }

    SECTION("bbox")
    {
      auto tree = octree<double, int>{32.0};

      SECTION("empty tree")
      {
        CHECK(tree.find_intersectors(vm::bbox3d{{0, 0, 0}, {1, 1, 1}}).empty());
      }

      SECTION("single node")
      {
        REQUIRE(tree.insert({{32, 32, 32}, {64, 64, 64}}, 1));
        REQUIRE(
          tree
          == octree<double, int>{
            32.0,
            inner_node{
              {-2, -2, -2, 2},
              {},
              kdl::vec_from(
                node{leaf_node{{-2, -2, -2, 1}, {}}},
                node{leaf_node{{0, -2, -2, 1}, {}}},
                node{leaf_node{{-2, 0, -2, 1}, {}}},
                node{leaf_node{{0, 0, -2, 1}, {}}},
                node{leaf_node{{-2, -2, 0, 1}, {}}},
                node{leaf_node{{0, -2, 0, 1}, {}}},
                node{leaf_node{{-2, 0, 0, 1}, {}}},
                node{leaf_node{{1, 1, 1, 0}, {1}}})}});

        // non-intersection tests:

        // not touching
        CHECK(tree.find_intersectors(vm::bbox3d{{0, 0, 0}, {16, 16, 16}}).empty());

        // intersection tests:

        // share a corner
        CHECK(
          tree.find_intersectors(vm::bbox3d{{0, 0, 0}, {32, 32, 32}})
          == std::vector<int>{1});

        // share a face
        CHECK(
          tree.find_intersectors(vm::bbox3d{{0, 32, 32}, {32, 32, 32}})
          == std::vector<int>{1});

        // fully inside leaf
        CHECK(
          tree.find_intersectors(vm::bbox3d{{40, 40, 40}, {48, 48, 48}})
          == std::vector<int>{1});

        // fully contains leaf
        CHECK(
          tree.find_intersectors(vm::bbox3d{{0, 0, 0}, {128, 128, 128}})
          == std::vector<int>{1});

        // partially contains leaf
        CHECK(
          tree.find_intersectors(vm::bbox3d{{48, 48, 48}, {128, 128, 128}})
          == std::vector<int>{1});
      }
    }
  }

  SECTION("find_containers")
  {
    auto tree = octree<double, int>{32.0};

    SECTION("empty tree")
    {
      CHECK(tree.find_containers({0, 0, 0}).empty());
    }

    SECTION("single node")
    {
      REQUIRE(tree.insert({{32, 32, 32}, {64, 64, 64}}, 1));
      REQUIRE(
        tree
        == octree<double, int>{
          32.0,
          inner_node{
            {-2, -2, -2, 2},
            {},
            kdl::vec_from(
              node{leaf_node{{-2, -2, -2, 1}, {}}},
              node{leaf_node{{0, -2, -2, 1}, {}}},
              node{leaf_node{{-2, 0, -2, 1}, {}}},
              node{leaf_node{{0, 0, -2, 1}, {}}},
              node{leaf_node{{-2, -2, 0, 1}, {}}},
              node{leaf_node{{0, -2, 0, 1}, {}}},
              node{leaf_node{{-2, 0, 0, 1}, {}}},
              node{leaf_node{{1, 1, 1, 0}, {1}}})}});

      // the leaf that contains the data does not contain the point
      CHECK(tree.find_containers({48, 48, 0}).empty());

      // the leaf that contains the data contains the point
      CHECK(tree.find_containers({48, 48, 48}) == std::vector<int>{1});

      // the leaf that contains the data contains the point as its min corner
      CHECK(tree.find_containers({32, 32, 32}) == std::vector<int>{1});

      // the leaf that contains the data contains the point as its max corner
      CHECK(tree.find_containers({64, 64, 64}) == std::vector<int>{1});
    }
  }
}

TEST_CASE("DynamicAabbTree")
{
  SECTION("10,000-ray, bbox, and point brute-force parity across zero-planes and edits")
  {
    auto rng = std::mt19937_64{0x2C5EED12ULL};
    auto coordDist = std::uniform_real_distribution<double>{-60000.0, 60000.0};
    auto sizeDist = std::uniform_real_distribution<double>{1.0, 512.0};
    auto dirDist = std::uniform_real_distribution<double>{-1.0, 1.0};

    auto boxes = std::vector<std::pair<vm::bbox3d, int>>{};
    boxes.reserve(2100);

    // Explicitly include boxes crossing x=0, y=0, z=0 and degenerate point boxes
    boxes.emplace_back(vm::bbox3d{{-32, -32, -32}, {32, 32, 32}}, 0);
    boxes.emplace_back(vm::bbox3d{{100, -16, 100}, {200, 16, 200}}, 1);
    boxes.emplace_back(vm::bbox3d{{-50, 100, -50}, {50, 200, 50}}, 2);
    boxes.emplace_back(vm::bbox3d{{500, 500, 500}, {500, 500, 500}}, 3);

    for (int id = 4; id < 2100; ++id)
    {
      const auto center = vm::vec3d{coordDist(rng), coordDist(rng), coordDist(rng)};
      const auto half =
        vm::vec3d{sizeDist(rng), sizeDist(rng), sizeDist(rng)} * 0.5;
      boxes.emplace_back(vm::bbox3d{center - half, center + half}, id);
    }

    auto tree = DynamicAabbTree<double, int>{};
    tree.build(boxes);

    // Perform incremental updates and removals so both build() and AVL balancing paths run
    for (int id = 100; id < 200; ++id)
    {
      CHECK(tree.remove(id));
      boxes[size_t(id)].second = -1;
    }
    for (int id = 200; id < 300; ++id)
    {
      const auto center = vm::vec3d{coordDist(rng), coordDist(rng), coordDist(rng)};
      const auto half = vm::vec3d{64.0, 64.0, 64.0};
      const auto newBounds = vm::bbox3d{center - half, center + half};
      tree.update(newBounds, id);
      boxes[size_t(id)].first = newBounds;
    }
    for (int extra = 2100; extra < 2200; ++extra)
    {
      const auto center = vm::vec3d{coordDist(rng), coordDist(rng), coordDist(rng)};
      const auto b =
        vm::bbox3d{center - vm::vec3d{40, 40, 40}, center + vm::vec3d{40, 40, 40}};
      CHECK(tree.insert(b, extra));
      boxes.emplace_back(b, extra);
    }

    CHECK(tree.size() == 2100u);
    CHECK(tree.height() <= 48);

    // 10,000 scripted rays
    for (int r = 0; r < 10000; ++r)
    {
      const auto origin = vm::vec3d{coordDist(rng), coordDist(rng), coordDist(rng)};
      auto dir = vm::vec3d{dirDist(rng), dirDist(rng), dirDist(rng)};
      if (vm::is_zero(dir, 1e-6))
      {
        dir = vm::vec3d{1, 0, 0};
      }
      const auto ray = vm::ray3d{origin, vm::normalize(dir)};

      auto actual = tree.find_intersectors(ray);
      std::ranges::sort(actual);

      auto expected = std::vector<int>{};
      for (const auto& [b, id] : boxes)
      {
        if (
          id >= 0
          && (b.contains(ray.origin) || vm::intersect_ray_bbox(ray, b).has_value()))
        {
          expected.push_back(id);
        }
      }
      CHECK(actual == expected);
    }

    // 500 bbox queries
    for (int q = 0; q < 500; ++q)
    {
      const auto center = vm::vec3d{coordDist(rng), coordDist(rng), coordDist(rng)};
      const auto qBox = vm::bbox3d{
        center - vm::vec3d{2000, 2000, 2000}, center + vm::vec3d{2000, 2000, 2000}};

      auto actual = tree.find_intersectors(qBox);
      std::ranges::sort(actual);

      auto expected = std::vector<int>{};
      for (const auto& [b, id] : boxes)
      {
        if (id >= 0 && qBox.intersects(b))
        {
          expected.push_back(id);
        }
      }
      CHECK(actual == expected);
    }

    // 500 point container queries (including exact box centers)
    for (int p = 0; p < 500; ++p)
    {
      const auto pt = (p < 250 && boxes[size_t(p * 4)].second >= 0)
                        ? boxes[size_t(p * 4)].first.center()
                        : vm::vec3d{coordDist(rng), coordDist(rng), coordDist(rng)};
      auto actual = tree.find_containers(pt);
      std::ranges::sort(actual);

      auto expected = std::vector<int>{};
      for (const auto& [b, id] : boxes)
      {
        if (id >= 0 && b.contains(pt))
        {
          expected.push_back(id);
        }
      }
      CHECK(actual == expected);
    }
  }

  SECTION("50,000 z=0-crossing sorted grid boxes maintain bounded AVL height")
  {
    auto tree = DynamicAabbTree<double, int>{};
    auto items = std::vector<std::pair<vm::bbox3d, int>>{};
    items.reserve(50000);

    int id = 0;
    for (int y = 0; y < 250; ++y)
    {
      for (int x = 0; x < 200; ++x)
      {
        const double wx = (x - 100) * 128.0;
        const double wy = (y - 125) * 128.0;
        items.emplace_back(
          vm::bbox3d{{wx, wy, -64.0}, {wx + 128.0, wy + 128.0, 64.0}}, id++);
      }
    }

    tree.build(items);
    CHECK(tree.size() == 50000u);
    CHECK(tree.height() <= 32);

    // Check incremental sorted insert + remove keeps balanced height
    auto incTree = DynamicAabbTree<double, int>{};
    for (int i = 0; i < 10000; ++i)
    {
      CHECK(incTree.insert(items[size_t(i)].first, items[size_t(i)].second));
    }
    CHECK(incTree.height() <= 24);

    for (int i = 0; i < 5000; ++i)
    {
      CHECK(incTree.remove(i));
    }
    CHECK(incTree.size() == 5000u);
    CHECK(incTree.height() <= 24);
  }

  SECTION("visit_nearest_to_ray matches brute-force minimum center distance across 500 boxes")
  {
    auto rng = std::mt19937_64{0xBEEF1234ULL};
    auto coordDist = std::uniform_real_distribution<double>{-5000.0, 5000.0};
    auto dirDist = std::uniform_real_distribution<double>{-1.0, 1.0};

    auto items = std::vector<std::pair<vm::bbox3d, int>>{};
    items.reserve(500);
    for (int i = 0; i < 500; ++i)
    {
      const auto c = vm::vec3d{coordDist(rng), coordDist(rng), coordDist(rng)};
      const auto b = vm::bbox3d{c - vm::vec3d{32, 32, 32}, c + vm::vec3d{32, 32, 32}};
      items.emplace_back(b, i);
    }

    auto tree = DynamicAabbTree<double, int>{};
    tree.build(items);

    for (int r = 0; r < 100; ++r)
    {
      const auto origin = vm::vec3d{coordDist(rng), coordDist(rng), coordDist(rng)};
      auto dir = vm::vec3d{dirDist(rng), dirDist(rng), dirDist(rng)};
      if (vm::is_zero(dir, 1e-6))
      {
        dir = vm::vec3d{1, 0, 0};
      }
      const auto ray = vm::ray3d{origin, vm::normalize(dir)};

      double bruteBest = std::numeric_limits<double>::infinity();
      for (const auto& [b, id] : items)
      {
        const double d =
          (b.contains(ray.origin) || vm::intersect_ray_bbox(ray, b).has_value())
            ? 0.0
            : std::max(0.0, vm::distance(ray, b.center()).distance - 0.5 * vm::length(b.size()));
        bruteBest = std::min(bruteBest, d);
      }

      double treeBest = std::numeric_limits<double>::infinity();
      tree.visit_nearest_to_ray(ray, [&](const int idx, double& bestDist) {
        const auto& b = items[static_cast<size_t>(idx)].first;
        const double d =
          (b.contains(ray.origin) || vm::intersect_ray_bbox(ray, b).has_value())
            ? 0.0
            : std::max(0.0, vm::distance(ray, b.center()).distance - 0.5 * vm::length(b.size()));
        if (d < treeBest)
        {
          treeBest = d;
          bestDist = d;
        }
      });

      CHECK(treeBest == Catch::Approx(bruteBest));
    }
  }
}
} // namespace tb::mdl
