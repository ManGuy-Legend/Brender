/* SPDX-FileCopyrightText: 2024-2025 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The Radial Tiling node, from radial_tiling_shared.h of Blender.

/* Naming convention for the Radial Tiling node code:
 * Let x and y be 2D vectors.
 * The length of X is expressed as l_x, which is an abbreviation of length_x.
 * The counterclockwise unsigned angle in [0.0, M_TAU] from X to Y is expressed as x_A_y, which
 * is an abbreviation of x_Angle_y. The singed angle in [-M_PI, M_PI] from x to y is expressed
 * as x_SA_y, which is an abbreviation of x_SingedAngle_y. Counterclockwise angles are positive,
 * clockwise angles are negative. A signed angle from x to y of which the output is mirrored along
 * a certain vector is expressed as x_MSA_y, which is an abbreviation of x_MirroredSingedAngle_y.
 *
 * Let z and w be scalars.
 * The ratio z/w is expressed as z_R_w, which is an abbreviation of z_Ratio_y. */


float4
calculate_out_variables_irregular_circular(bool calculate_r_gon_parameter_field,
                                           bool calculate_max_unit_parameter,
                                           bool normalize_r_gon_parameter,
                                           float r_gon_sides,
                                           float r_gon_roundness,
                                           float2 coord,
                                           float l_coord)
{
#ifdef ADAPT_TO_SVM
  /* Silence compiler warnings. */
  (void)calculate_r_gon_parameter_field;
  (void)calculate_max_unit_parameter;
#endif

  float x_axis_A_coord = atan2(coord.y, coord.x) + float(coord.y < float(0.0)) * TWO_PI;
  float segment_divider_A_angle_bisector = PI / r_gon_sides;
  float segment_divider_A_next_segment_divider = float(2.0) * segment_divider_A_angle_bisector;
  float segment_id = floor(x_axis_A_coord / segment_divider_A_next_segment_divider);
  float segment_divider_A_coord = x_axis_A_coord -
                                  segment_id * segment_divider_A_next_segment_divider;
  float segment_divider_A_bevel_start = segment_divider_A_angle_bisector -
                                        atan((float(1.0) - r_gon_roundness) *
                                              tan(segment_divider_A_angle_bisector));

  float last_angle_bisector_A_x_axis = PI -
                                       floor(r_gon_sides) * segment_divider_A_angle_bisector;
  float last_segment_divider_A_x_axis = float(2.0) * last_angle_bisector_A_x_axis;
  float inner_last_bevel_start_A_x_axis = last_angle_bisector_A_x_axis -
                                          atan((float(1.0) - r_gon_roundness) *
                                                tan(last_angle_bisector_A_x_axis));
  float l_last_circle_radius = r_gon_roundness * tan(last_angle_bisector_A_x_axis) /
                               tan(float(0.5) * (segment_divider_A_angle_bisector +
                                                  last_angle_bisector_A_x_axis));
  float2 last_circle_center = float2(
      (cos(inner_last_bevel_start_A_x_axis) /
       cos(last_angle_bisector_A_x_axis - inner_last_bevel_start_A_x_axis)) -
          l_last_circle_radius * cos(last_angle_bisector_A_x_axis),
      l_last_circle_radius * sin(last_angle_bisector_A_x_axis) -
          (sin(inner_last_bevel_start_A_x_axis) /
           cos(last_angle_bisector_A_x_axis - inner_last_bevel_start_A_x_axis)));
  float2 outer_last_bevel_start = last_circle_center +
                                  l_last_circle_radius *
                                      float2(cos(segment_divider_A_angle_bisector),
                                                  sin(segment_divider_A_angle_bisector));
  float x_axis_A_outer_last_bevel_start = atan(outer_last_bevel_start.y /
                                                outer_last_bevel_start.x);
  float outer_last_bevel_start_A_angle_bisector = segment_divider_A_angle_bisector -
                                                  x_axis_A_outer_last_bevel_start;

  if ((x_axis_A_coord >= x_axis_A_outer_last_bevel_start) &&
      (x_axis_A_coord < TWO_PI - last_segment_divider_A_x_axis - x_axis_A_outer_last_bevel_start))
  {
    float bevel_start_A_angle_bisector = segment_divider_A_angle_bisector -
                                         segment_divider_A_bevel_start;

    if (((segment_divider_A_coord >= segment_divider_A_bevel_start) &&
         (segment_divider_A_coord <
          segment_divider_A_next_segment_divider - segment_divider_A_bevel_start)) ||
        (x_axis_A_coord >=
         TWO_PI - last_segment_divider_A_x_axis - segment_divider_A_bevel_start) ||
        (x_axis_A_coord < segment_divider_A_bevel_start))
    {
      /* Regular straight part. */

      float l_angle_bisector = float(0.0);
      float r_gon_parameter = float(0.0);
      float max_unit_parameter = float(0.0);

      l_angle_bisector = l_coord *
                         cos(segment_divider_A_angle_bisector - segment_divider_A_coord);

      float spline_start_A_bevel_start = (float(1.0) - r_gon_roundness) *
                                         segment_divider_A_bevel_start;

      if ((x_axis_A_coord >=
           TWO_PI - last_segment_divider_A_x_axis - segment_divider_A_angle_bisector) ||
          (x_axis_A_coord < segment_divider_A_angle_bisector))
      {
        /* Irregular rounded outer part. */

        float effective_roundness = float(1.0) - tan(segment_divider_A_angle_bisector -
                                                      x_axis_A_outer_last_bevel_start) /
                                                     tan(segment_divider_A_angle_bisector);
        float spline_start_outer_last_bevel_start = (float(1.0) - effective_roundness) *
                                                    x_axis_A_outer_last_bevel_start;

        if (true) {
          r_gon_parameter = l_angle_bisector * tan(abs(segment_divider_A_angle_bisector -
                                                          segment_divider_A_coord));
          if (segment_divider_A_coord < segment_divider_A_angle_bisector) {
            r_gon_parameter *= -float(1.0);
          }
          if (normalize_r_gon_parameter) {
            float normalize_based_on_l_angle_bisector =
                l_angle_bisector * tan(outer_last_bevel_start_A_angle_bisector) +
                spline_start_outer_last_bevel_start *
                    (float(0.5) * l_angle_bisector + float(0.5)) +
                effective_roundness * x_axis_A_outer_last_bevel_start;

            r_gon_parameter /= normalize_based_on_l_angle_bisector;
          }
        }
      }
      else {
        /* Regular straight part. */

        float spline_start_A_bevel_start = (float(1.0) - r_gon_roundness) *
                                           segment_divider_A_bevel_start;

        if (true) {
          r_gon_parameter = l_angle_bisector * tan(abs(segment_divider_A_angle_bisector -
                                                          segment_divider_A_coord));
          if (segment_divider_A_coord < segment_divider_A_angle_bisector) {
            r_gon_parameter *= -float(1.0);
          }
          if (normalize_r_gon_parameter) {
            float normalize_based_on_l_angle_bisector =
                l_angle_bisector * tan(bevel_start_A_angle_bisector) +
                spline_start_A_bevel_start * (float(0.5) * l_angle_bisector + float(0.5)) +
                r_gon_roundness * segment_divider_A_bevel_start;

            r_gon_parameter /= normalize_based_on_l_angle_bisector;
          }
        }
      }

      if (true) {
        r_gon_parameter = l_angle_bisector *
                          tan(abs(segment_divider_A_angle_bisector - segment_divider_A_coord));
        if (segment_divider_A_coord < segment_divider_A_angle_bisector) {
          r_gon_parameter *= -float(1.0);
        }

        if (normalize_r_gon_parameter) {
          if ((x_axis_A_coord >=
               TWO_PI - last_segment_divider_A_x_axis - segment_divider_A_angle_bisector) ||
              (x_axis_A_coord < segment_divider_A_angle_bisector))
          {
            /* Irregular rounded outer part. */

            float effective_roundness = float(1.0) - tan(segment_divider_A_angle_bisector -
                                                          x_axis_A_outer_last_bevel_start) /
                                                         tan(segment_divider_A_angle_bisector);
            float spline_start_outer_last_bevel_start = (float(1.0) - effective_roundness) *
                                                        x_axis_A_outer_last_bevel_start;

            float normalize_based_on_l_angle_bisector =
                l_angle_bisector * tan(outer_last_bevel_start_A_angle_bisector) +
                spline_start_outer_last_bevel_start *
                    (float(0.5) * l_angle_bisector + float(0.5)) +
                effective_roundness * x_axis_A_outer_last_bevel_start;

            r_gon_parameter /= normalize_based_on_l_angle_bisector;
          }
          else {
            /* Regular straight part. */

            float spline_start_A_bevel_start = (float(1.0) - r_gon_roundness) *
                                               segment_divider_A_bevel_start;

            float normalize_based_on_l_angle_bisector =
                l_angle_bisector * tan(bevel_start_A_angle_bisector) +
                spline_start_A_bevel_start * (float(0.5) * l_angle_bisector + float(0.5)) +
                r_gon_roundness * segment_divider_A_bevel_start;

            r_gon_parameter /= normalize_based_on_l_angle_bisector;
          }
        }
      }
      if (true) {
        max_unit_parameter = tan(bevel_start_A_angle_bisector) + spline_start_A_bevel_start +
                             r_gon_roundness * segment_divider_A_bevel_start;
      }
      return float4(l_angle_bisector,
                         r_gon_parameter,
                         max_unit_parameter,
                         segment_id * segment_divider_A_next_segment_divider +
                             segment_divider_A_angle_bisector);
    }
    else {
      /* Regular rounded part. */

      /* SA == Signed Angle in [-M_PI, M_PI]. Counterclockwise angles are positive, clockwise
       * angles are negative.*/
      float nearest_segment_divider_SA_coord = segment_divider_A_coord -
                                               float(segment_divider_A_coord >
                                                     segment_divider_A_angle_bisector) *
                                                   segment_divider_A_next_segment_divider;
      float l_angle_bisector = float(0.0);
      float r_gon_parameter = float(0.0);
      float max_unit_parameter = float(0.0);

      float l_circle_center = (float(1.0) - r_gon_roundness) /
                              cos(segment_divider_A_angle_bisector);
      float l_coord_R_l_bevel_start = cos(nearest_segment_divider_SA_coord) * l_circle_center +
                                      sqrt(sqr(cos(nearest_segment_divider_SA_coord) *
                                                l_circle_center) +
                                            sqr(r_gon_roundness) - sqr(l_circle_center));

      l_angle_bisector = l_coord / l_coord_R_l_bevel_start;

      float spline_start_A_bevel_start = (float(1.0) - r_gon_roundness) *
                                         segment_divider_A_bevel_start;

      if (true) {
        float coord_A_bevel_start = segment_divider_A_bevel_start -
                                    abs(nearest_segment_divider_SA_coord);
        r_gon_parameter = l_coord * sin(bevel_start_A_angle_bisector);

        if (coord_A_bevel_start < spline_start_A_bevel_start) {
          r_gon_parameter += l_coord * cos(bevel_start_A_angle_bisector) * coord_A_bevel_start +
                             float(0.5) *
                                 (float(1.0) - l_coord * cos(bevel_start_A_angle_bisector)) *
                                 sqr(coord_A_bevel_start) / spline_start_A_bevel_start;
        }
        else {
          r_gon_parameter += spline_start_A_bevel_start *
                                 (float(0.5) * l_coord * cos(bevel_start_A_angle_bisector) -
                                  float(0.5)) +
                             coord_A_bevel_start;
        }
        if (segment_divider_A_coord < segment_divider_A_angle_bisector) {
          r_gon_parameter *= -float(1.0);
        }
        if (normalize_r_gon_parameter) {
          float normalize_based_on_l_angle_bisector =
              l_angle_bisector * tan(bevel_start_A_angle_bisector) +
              spline_start_A_bevel_start * (float(0.5) * l_angle_bisector + float(0.5)) +
              r_gon_roundness * segment_divider_A_bevel_start;
          float normalize_based_on_l_coord =
              l_coord * sin(bevel_start_A_angle_bisector) +
              spline_start_A_bevel_start *
                  (float(0.5) * l_coord * cos(bevel_start_A_angle_bisector) + float(0.5)) +
              r_gon_roundness * segment_divider_A_bevel_start;

          /* For r_gon_roundness -> 1.0 the normalize_based_on_l_angle_bisector field and
           * normalize_based_on_l_coord field converge against the same scalar field. */
          r_gon_parameter /= lerp(normalize_based_on_l_angle_bisector,
                                 normalize_based_on_l_coord,
                                 coord_A_bevel_start / segment_divider_A_bevel_start);
        }
      }
      if (true) {
        max_unit_parameter = tan(bevel_start_A_angle_bisector) + spline_start_A_bevel_start +
                             r_gon_roundness * segment_divider_A_bevel_start;
      }
      return float4(l_angle_bisector,
                         r_gon_parameter,
                         max_unit_parameter,
                         segment_id * segment_divider_A_next_segment_divider +
                             segment_divider_A_angle_bisector);
    }
  }
  else {
    float inner_last_bevel_start_A_last_angle_bisector = last_angle_bisector_A_x_axis -
                                                         inner_last_bevel_start_A_x_axis;

    if ((x_axis_A_coord >=
         TWO_PI - last_segment_divider_A_x_axis + inner_last_bevel_start_A_x_axis) &&
        (x_axis_A_coord < TWO_PI - inner_last_bevel_start_A_x_axis))
    {
      /* Irregular straight part. */

      float l_angle_bisector = float(0.0);
      float r_gon_parameter = float(0.0);
      float max_unit_parameter = float(0.0);

      float l_angle_bisector_R_l_last_angle_bisector = cos(segment_divider_A_angle_bisector) /
                                                       cos(last_angle_bisector_A_x_axis);
      float l_last_angle_bisector = l_coord *
                                    cos(last_angle_bisector_A_x_axis - segment_divider_A_coord);

      l_angle_bisector = l_angle_bisector_R_l_last_angle_bisector * l_last_angle_bisector;

      float spline_start_A_bevel_start = (float(1.0) - r_gon_roundness) *
                                         inner_last_bevel_start_A_x_axis;

      if (true) {
        r_gon_parameter = l_angle_bisector_R_l_last_angle_bisector * l_last_angle_bisector *
                          tan(abs(last_angle_bisector_A_x_axis - segment_divider_A_coord));
        if (segment_divider_A_coord < last_angle_bisector_A_x_axis) {
          r_gon_parameter *= -float(1.0);
        }
        if (normalize_r_gon_parameter) {
          float normalize_based_on_l_l_angle_bisector =
              l_angle_bisector_R_l_last_angle_bisector *
              (l_last_angle_bisector * tan(inner_last_bevel_start_A_last_angle_bisector) +
               spline_start_A_bevel_start * (float(0.5) * l_last_angle_bisector + float(0.5)) +
               r_gon_roundness * inner_last_bevel_start_A_x_axis);

          r_gon_parameter /= normalize_based_on_l_l_angle_bisector;
        }
      }
      if (true) {
        max_unit_parameter = tan(inner_last_bevel_start_A_last_angle_bisector) +
                             l_angle_bisector_R_l_last_angle_bisector *
                                 (spline_start_A_bevel_start *
                                      ((float(0.5) / l_angle_bisector_R_l_last_angle_bisector) +
                                       float(0.5)) +
                                  r_gon_roundness * inner_last_bevel_start_A_x_axis);
      }
      return float4(l_angle_bisector,
                         r_gon_parameter,
                         max_unit_parameter,
                         segment_id * segment_divider_A_next_segment_divider +
                             last_angle_bisector_A_x_axis);
    }
    else {
      /* Irregular rounded part. */

      /* MSA == Mirrored Signed Angle. The values are mirrored around the last angle bisector
       * to avoid a case distinction. */
      float nearest_segment_divider_MSA_coord = atan2(coord.y, coord.x);
      if ((x_axis_A_coord >=
           TWO_PI - last_segment_divider_A_x_axis - x_axis_A_outer_last_bevel_start) &&
          (x_axis_A_coord < TWO_PI - last_angle_bisector_A_x_axis))
      {
        nearest_segment_divider_MSA_coord += last_segment_divider_A_x_axis;
        nearest_segment_divider_MSA_coord *= -float(1.0);
      }
      float l_angle_bisector = float(0.0);
      float r_gon_parameter = float(0.0);
      float max_unit_parameter = float(0.0);
      float x_axis_A_angle_bisector = float(0.0);

      float l_coord_R_l_last_angle_bisector =
          sin(nearest_segment_divider_MSA_coord) * last_circle_center.y +
          cos(nearest_segment_divider_MSA_coord) * last_circle_center.x +
          sqrt(sqr(sin(nearest_segment_divider_MSA_coord) * last_circle_center.y +
                    cos(nearest_segment_divider_MSA_coord) * last_circle_center.x) +
                sqr(l_last_circle_radius) - sqr(last_circle_center.x) - sqr(last_circle_center.y));
      float l_angle_bisector_R_l_last_angle_bisector = cos(segment_divider_A_angle_bisector) /
                                                       cos(last_angle_bisector_A_x_axis);
      float l_last_angle_bisector = l_coord / l_coord_R_l_last_angle_bisector;

      l_angle_bisector = l_angle_bisector_R_l_last_angle_bisector * l_last_angle_bisector;

      if (nearest_segment_divider_MSA_coord < float(0.0)) {
        /* Irregular rounded inner part. */

        float spline_start_A_bevel_start = (float(1.0) - r_gon_roundness) *
                                           inner_last_bevel_start_A_x_axis;

        if (true) {
          float coord_A_bevel_start = inner_last_bevel_start_A_x_axis -
                                      abs(nearest_segment_divider_MSA_coord);
          r_gon_parameter = l_angle_bisector_R_l_last_angle_bisector * l_coord *
                            sin(inner_last_bevel_start_A_last_angle_bisector);

          if (coord_A_bevel_start < spline_start_A_bevel_start) {
            r_gon_parameter +=
                l_angle_bisector_R_l_last_angle_bisector *
                (l_coord * cos(inner_last_bevel_start_A_last_angle_bisector) *
                     coord_A_bevel_start +
                 float(0.5) *
                     (float(1.0) - l_coord * cos(inner_last_bevel_start_A_last_angle_bisector)) *
                     sqr(coord_A_bevel_start) / spline_start_A_bevel_start);
          }
          else {
            r_gon_parameter += l_angle_bisector_R_l_last_angle_bisector *
                               (spline_start_A_bevel_start *
                                    (float(0.5) * l_coord *
                                         cos(inner_last_bevel_start_A_last_angle_bisector) -
                                     float(0.5)) +
                                coord_A_bevel_start);
          }
          if (segment_divider_A_coord < last_angle_bisector_A_x_axis) {
            r_gon_parameter *= -float(1.0);
          }
          if (normalize_r_gon_parameter) {
            float normalize_based_on_l_l_angle_bisector =
                l_last_angle_bisector * tan(inner_last_bevel_start_A_last_angle_bisector) +
                spline_start_A_bevel_start * (float(0.5) * l_last_angle_bisector + float(0.5)) +
                r_gon_roundness * inner_last_bevel_start_A_x_axis;
            float normalize_based_on_l_coord =
                l_coord * sin(inner_last_bevel_start_A_last_angle_bisector) +
                spline_start_A_bevel_start *
                    (float(0.5) * l_coord * cos(inner_last_bevel_start_A_last_angle_bisector) +
                     float(0.5)) +
                r_gon_roundness * inner_last_bevel_start_A_x_axis;

            /* For r_gon_roundness -> 1.0 the normalize_based_on_l_l_angle_bisector field and
             * normalize_based_on_l_coord field converge against the same scalar field. */
            r_gon_parameter /= l_angle_bisector_R_l_last_angle_bisector *
                               lerp(normalize_based_on_l_l_angle_bisector,
                                   normalize_based_on_l_coord,
                                   coord_A_bevel_start / inner_last_bevel_start_A_x_axis);
          }
        }
        if (true) {
          max_unit_parameter = tan(inner_last_bevel_start_A_last_angle_bisector) +
                               l_angle_bisector_R_l_last_angle_bisector *
                                   (spline_start_A_bevel_start *
                                        ((float(0.5) / l_angle_bisector_R_l_last_angle_bisector) +
                                         float(0.5)) +
                                    r_gon_roundness * inner_last_bevel_start_A_x_axis);
        }
        x_axis_A_angle_bisector = segment_id * segment_divider_A_next_segment_divider +
                                  last_angle_bisector_A_x_axis;
      }
      else {
        /* Irregular rounded outer part. */

        float effective_roundness = float(1.0) - tan(segment_divider_A_angle_bisector -
                                                      x_axis_A_outer_last_bevel_start) /
                                                     tan(segment_divider_A_angle_bisector);
        float spline_start_outer_last_bevel_start = (float(1.0) - effective_roundness) *
                                                    x_axis_A_outer_last_bevel_start;

        if (true) {
          float coord_A_bevel_start = x_axis_A_outer_last_bevel_start -
                                      abs(nearest_segment_divider_MSA_coord);
          r_gon_parameter = l_coord * sin(outer_last_bevel_start_A_angle_bisector);

          if (coord_A_bevel_start < spline_start_outer_last_bevel_start) {
            r_gon_parameter += l_coord * cos(outer_last_bevel_start_A_angle_bisector) *
                                   coord_A_bevel_start +
                               float(0.5) *
                                   (float(1.0) -
                                    l_coord * cos(outer_last_bevel_start_A_angle_bisector)) *
                                   sqr(coord_A_bevel_start) / spline_start_outer_last_bevel_start;
          }
          else {
            r_gon_parameter += spline_start_outer_last_bevel_start *
                                   (float(0.5) * l_coord *
                                        cos(outer_last_bevel_start_A_angle_bisector) -
                                    float(0.5)) +
                               coord_A_bevel_start;
          }
          if (segment_divider_A_coord < segment_divider_A_angle_bisector) {
            r_gon_parameter *= -float(1.0);
          }
          if (normalize_r_gon_parameter) {
            float normalize_based_on_l_angle_bisector =
                l_angle_bisector * tan(outer_last_bevel_start_A_angle_bisector) +
                spline_start_outer_last_bevel_start *
                    (float(0.5) * l_angle_bisector + float(0.5)) +
                effective_roundness * x_axis_A_outer_last_bevel_start;
            float normalize_based_on_l_coord =
                l_coord * sin(outer_last_bevel_start_A_angle_bisector) +
                spline_start_outer_last_bevel_start *
                    (float(0.5) * l_coord * cos(outer_last_bevel_start_A_angle_bisector) +
                     float(0.5)) +
                effective_roundness * x_axis_A_outer_last_bevel_start;

            /* For effective_roundness -> 1.0 the normalize_based_on_l_angle_bisector field and
             * normalize_based_on_l_coord field converge against the same scalar field. */
            r_gon_parameter /= lerp(normalize_based_on_l_angle_bisector,
                                   normalize_based_on_l_coord,
                                   coord_A_bevel_start / x_axis_A_outer_last_bevel_start);
          }
        }
        if (true) {
          float bevel_start_A_angle_bisector = segment_divider_A_angle_bisector -
                                               segment_divider_A_bevel_start;
          float spline_start_A_bevel_start = (float(1.0) - r_gon_roundness) *
                                             segment_divider_A_bevel_start;

          max_unit_parameter = tan(bevel_start_A_angle_bisector) + spline_start_A_bevel_start +
                               r_gon_roundness * segment_divider_A_bevel_start;
        }
        x_axis_A_angle_bisector = segment_id * segment_divider_A_next_segment_divider +
                                  segment_divider_A_angle_bisector;
      }
      return float4(
          l_angle_bisector, r_gon_parameter, max_unit_parameter, x_axis_A_angle_bisector);
    }
  }
}

float4 calculate_out_variables(bool calculate_r_gon_parameter_field,
                                          bool calculate_max_unit_parameter,
                                          bool normalize_r_gon_parameter,
                                          float r_gon_sides,
                                          float r_gon_roundness,
                                          float2 coord)
{
#ifdef ADAPT_TO_SVM
  /* Silence compiler warnings. */
  (void)calculate_r_gon_parameter_field;
  (void)calculate_max_unit_parameter;
#endif

  float l_coord = sqrt(sqr(coord.x) + sqr(coord.y));
  float4 out_variables;

  if (frac(r_gon_sides) == float(0.0)) {
    float x_axis_A_coord = atan2(coord.y, coord.x) + float(coord.y < float(0.0)) * TWO_PI;
    float segment_divider_A_angle_bisector = PI / r_gon_sides;
    float segment_divider_A_next_segment_divider = float(2.0) * segment_divider_A_angle_bisector;
    float segment_id = floor(x_axis_A_coord / segment_divider_A_next_segment_divider);
    float segment_divider_A_coord = x_axis_A_coord -
                                    segment_id * segment_divider_A_next_segment_divider;

    if (r_gon_roundness == float(0.0)) {
      /* Regular straight part. */

      float l_angle_bisector = float(0.0);
      float r_gon_parameter = float(0.0);
      float max_unit_parameter = float(0.0);

      l_angle_bisector = l_coord *
                         cos(segment_divider_A_angle_bisector - segment_divider_A_coord);

      if (true) {
        r_gon_parameter = l_angle_bisector *
                          tan(abs(segment_divider_A_angle_bisector - segment_divider_A_coord));
        if (segment_divider_A_coord < segment_divider_A_angle_bisector) {
          r_gon_parameter *= -float(1.0);
        }
        if (normalize_r_gon_parameter && (r_gon_sides != float(2.0)) &&
            (l_angle_bisector != float(0.0)))
        {
          r_gon_parameter /= l_angle_bisector * tan(segment_divider_A_angle_bisector);
        }
      }
      if (true) {
        max_unit_parameter = (r_gon_sides != float(2.0)) ? tan(segment_divider_A_angle_bisector) :
                                                           float(0.0);
      }
      out_variables = float4(l_angle_bisector,
                                  r_gon_parameter,
                                  max_unit_parameter,
                                  segment_id * segment_divider_A_next_segment_divider +
                                      segment_divider_A_angle_bisector);
    }
    else if (r_gon_roundness == float(1.0)) {
      /* Regular rounded part. */

      float r_gon_parameter = float(0.0);
      if (true) {
        r_gon_parameter = abs(segment_divider_A_angle_bisector - segment_divider_A_coord);
        if (segment_divider_A_coord < segment_divider_A_angle_bisector) {
          r_gon_parameter *= -float(1.0);
        }
        if (normalize_r_gon_parameter) {
          r_gon_parameter /= segment_divider_A_angle_bisector;
        }
      }
      out_variables = float4(l_coord,
                                  r_gon_parameter,
                                  segment_divider_A_angle_bisector,
                                  segment_id * segment_divider_A_next_segment_divider +
                                      segment_divider_A_angle_bisector);
    }
    else {
      float segment_divider_A_bevel_start = segment_divider_A_angle_bisector -
                                            atan((float(1.0) - r_gon_roundness) *
                                                  tan(segment_divider_A_angle_bisector));
      float bevel_start_A_angle_bisector = segment_divider_A_angle_bisector -
                                           segment_divider_A_bevel_start;

      if ((segment_divider_A_coord >=
           segment_divider_A_next_segment_divider - segment_divider_A_bevel_start) ||
          (segment_divider_A_coord < segment_divider_A_bevel_start))
      {
        /* Regular rounded part. */

        /* SA == Signed Angle in [-M_PI, M_PI]. Counterclockwise angles are positive, clockwise
         * angles are negative.*/
        float nearest_segment_divider_SA_coord = segment_divider_A_coord -
                                                 float(segment_divider_A_coord >
                                                       segment_divider_A_angle_bisector) *
                                                     segment_divider_A_next_segment_divider;
        float l_angle_bisector = float(0.0);
        float r_gon_parameter = float(0.0);
        float max_unit_parameter = float(0.0);

        float l_circle_center = (float(1.0) - r_gon_roundness) /
                                cos(segment_divider_A_angle_bisector);
        float l_coord_R_l_bevel_start = cos(nearest_segment_divider_SA_coord) * l_circle_center +
                                        sqrt(sqr(cos(nearest_segment_divider_SA_coord) *
                                                  l_circle_center) +
                                              sqr(r_gon_roundness) - sqr(l_circle_center));

        l_angle_bisector = l_coord / l_coord_R_l_bevel_start;

        float spline_start_A_bevel_start = (float(1.0) - r_gon_roundness) *
                                           segment_divider_A_bevel_start;

        if (true) {
          float coord_A_bevel_start = segment_divider_A_bevel_start -
                                      abs(nearest_segment_divider_SA_coord);
          r_gon_parameter = l_coord * sin(bevel_start_A_angle_bisector);

          if (coord_A_bevel_start < spline_start_A_bevel_start) {
            r_gon_parameter += l_coord * cos(bevel_start_A_angle_bisector) * coord_A_bevel_start +
                               float(0.5) *
                                   (float(1.0) - l_coord * cos(bevel_start_A_angle_bisector)) *
                                   sqr(coord_A_bevel_start) / spline_start_A_bevel_start;
          }
          else {
            r_gon_parameter += spline_start_A_bevel_start *
                                   (float(0.5) * l_coord * cos(bevel_start_A_angle_bisector) -
                                    float(0.5)) +
                               coord_A_bevel_start;
          }
          if (segment_divider_A_coord < segment_divider_A_angle_bisector) {
            r_gon_parameter *= -float(1.0);
          }
          if (normalize_r_gon_parameter) {
            float normalize_based_on_l_angle_bisector =
                l_angle_bisector * tan(bevel_start_A_angle_bisector) +
                spline_start_A_bevel_start * (float(0.5) * l_angle_bisector + float(0.5)) +
                r_gon_roundness * segment_divider_A_bevel_start;
            float normalize_based_on_l_coord =
                l_coord * sin(bevel_start_A_angle_bisector) +
                spline_start_A_bevel_start *
                    (float(0.5) * l_coord * cos(bevel_start_A_angle_bisector) + float(0.5)) +
                r_gon_roundness * segment_divider_A_bevel_start;

            /* For r_gon_roundness -> 1.0 the normalize_based_on_l_angle_bisector field and
             * normalize_based_on_l_coord field converge against the same scalar field. */
            r_gon_parameter /= lerp(normalize_based_on_l_angle_bisector,
                                   normalize_based_on_l_coord,
                                   coord_A_bevel_start / segment_divider_A_bevel_start);
          }
        }
        if (true) {
          max_unit_parameter = tan(bevel_start_A_angle_bisector) + spline_start_A_bevel_start +
                               r_gon_roundness * segment_divider_A_bevel_start;
        }
        out_variables = float4(l_angle_bisector,
                                    r_gon_parameter,
                                    max_unit_parameter,
                                    segment_id * segment_divider_A_next_segment_divider +
                                        segment_divider_A_angle_bisector);
      }
      else {
        /* Regular straight part. */

        float l_angle_bisector = float(0.0);
        float r_gon_parameter = float(0.0);
        float max_unit_parameter = float(0.0);

        l_angle_bisector = l_coord *
                           cos(segment_divider_A_angle_bisector - segment_divider_A_coord);

        float spline_start_A_bevel_start = (float(1.0) - r_gon_roundness) *
                                           segment_divider_A_bevel_start;

        if (true) {
          r_gon_parameter = l_angle_bisector * tan(abs(segment_divider_A_angle_bisector -
                                                          segment_divider_A_coord));
          if (segment_divider_A_coord < segment_divider_A_angle_bisector) {
            r_gon_parameter *= -float(1.0);
          }
          if (normalize_r_gon_parameter) {
            float normalize_based_on_l_angle_bisector =
                l_angle_bisector * tan(bevel_start_A_angle_bisector) +
                spline_start_A_bevel_start * (float(0.5) * l_angle_bisector + float(0.5)) +
                r_gon_roundness * segment_divider_A_bevel_start;

            r_gon_parameter /= normalize_based_on_l_angle_bisector;
          }
        }
        if (true) {
          max_unit_parameter = tan(bevel_start_A_angle_bisector) + spline_start_A_bevel_start +
                               r_gon_roundness * segment_divider_A_bevel_start;
        }
        out_variables = float4(l_angle_bisector,
                                    r_gon_parameter,
                                    max_unit_parameter,
                                    segment_id * segment_divider_A_next_segment_divider +
                                        segment_divider_A_angle_bisector);
      }
    }
  }
  else {
    if (r_gon_roundness == float(0.0)) {
      float x_axis_A_coord = atan2(coord.y, coord.x) + float(coord.y < float(0.0)) * TWO_PI;
      float segment_divider_A_angle_bisector = PI / r_gon_sides;
      float segment_divider_A_next_segment_divider = float(2.0) * segment_divider_A_angle_bisector;
      float segment_id = floor(x_axis_A_coord / segment_divider_A_next_segment_divider);
      float segment_divider_A_coord = x_axis_A_coord -
                                      segment_id * segment_divider_A_next_segment_divider;

      float last_angle_bisector_A_x_axis = PI -
                                           floor(r_gon_sides) * segment_divider_A_angle_bisector;
      float last_segment_divider_A_x_axis = float(2.0) * last_angle_bisector_A_x_axis;

      if (x_axis_A_coord < TWO_PI - last_segment_divider_A_x_axis) {
        /* Regular straight part. */

        float l_angle_bisector = float(0.0);
        float r_gon_parameter = float(0.0);
        float max_unit_parameter = float(0.0);

        l_angle_bisector = l_coord *
                           cos(segment_divider_A_angle_bisector - segment_divider_A_coord);
        if (true) {
          r_gon_parameter = l_angle_bisector * tan(abs(segment_divider_A_angle_bisector -
                                                          segment_divider_A_coord));
          if (segment_divider_A_coord < segment_divider_A_angle_bisector) {
            r_gon_parameter *= -float(1.0);
          }
          if (normalize_r_gon_parameter && (l_angle_bisector != float(0.0))) {
            r_gon_parameter /= l_angle_bisector * tan(segment_divider_A_angle_bisector);
          }
        }
        if (true) {
          max_unit_parameter = tan(segment_divider_A_angle_bisector);
        }
        out_variables = float4(l_angle_bisector,
                                    r_gon_parameter,
                                    max_unit_parameter,
                                    segment_id * segment_divider_A_next_segment_divider +
                                        segment_divider_A_angle_bisector);
      }
      else {
        /* Irregular straight part. */

        float l_angle_bisector = float(0.0);
        float r_gon_parameter = float(0.0);
        float max_unit_parameter = float(0.0);

        float l_angle_bisector_R_l_last_angle_bisector = cos(segment_divider_A_angle_bisector) /
                                                         cos(last_angle_bisector_A_x_axis);
        float l_last_angle_bisector = l_coord *
                                      cos(last_angle_bisector_A_x_axis - segment_divider_A_coord);

        l_angle_bisector = l_angle_bisector_R_l_last_angle_bisector * l_last_angle_bisector;

        if (true) {
          r_gon_parameter = l_angle_bisector_R_l_last_angle_bisector * l_last_angle_bisector *
                            tan(abs(last_angle_bisector_A_x_axis - segment_divider_A_coord));
          if (segment_divider_A_coord < last_angle_bisector_A_x_axis) {
            r_gon_parameter *= -float(1.0);
          }
          if (normalize_r_gon_parameter) {
            r_gon_parameter /= l_angle_bisector_R_l_last_angle_bisector * l_last_angle_bisector *
                               tan(last_angle_bisector_A_x_axis);
          }
        }
        if (true) {
          max_unit_parameter = tan(last_angle_bisector_A_x_axis);
        }
        out_variables = float4(l_angle_bisector,
                                    r_gon_parameter,
                                    max_unit_parameter,
                                    segment_id * segment_divider_A_next_segment_divider +
                                        last_angle_bisector_A_x_axis);
      }
    }
#ifdef ADAPT_TO_GEOMETRY_NODES
    else if (r_gon_roundness == float(1.0)) {
      out_variables = calculate_out_variables_full_roundness_irregular_circular(
          calculate_r_gon_parameter_field, normalize_r_gon_parameter, r_gon_sides, coord, l_coord);
    }
#endif
    else {
      out_variables = calculate_out_variables_irregular_circular(calculate_r_gon_parameter_field,
                                                                 calculate_max_unit_parameter,
                                                                 normalize_r_gon_parameter,
                                                                 r_gon_sides,
                                                                 r_gon_roundness,
                                                                 coord,
                                                                 l_coord);
    }
  }

  if ((coord.x == float(0.0)) && (coord.y == float(0.0))) {
    /* The r_gon_parameter is defined to 0 when it is not normalized and the input coordinate is
     * the zero vector. */
    out_variables.y = float(0.0);
  }

  if (normalize_r_gon_parameter) {
    /* Normalize r_gon_parameter from a [-1, 1] interval to a [0, 1] interval. */
    out_variables.y = float(0.5) * out_variables.y + float(0.5);
  }
  else {
    out_variables.x -= float(1.0);
  }

  return out_variables;
}

float calculate_out_segment_id(float r_gon_sides, float2 coord)
{
  return floor(r_gon_sides *
                ((atan2(coord.y, coord.x) / TWO_PI) + float(coord.y < float(0.0))));
}

/* Undefine macros used for code adaption. */
