from hgraph._hg_test_extension import scalar_conversion_context_rejections, scalar_family_conversions


def test_scalar_pair_conversion_resolves_an_unresolved_destination():
    from hgraph._hg_test_extension import test_scalar_family_tuple_from_python

    assert test_scalar_family_tuple_from_python((7,)) == ("integer", 8, 7)


def test_scalar_conversion_context_rejects_input_operations():
    assert scalar_conversion_context_rejections() == (True, True)


def test_scalar_family_conversions_cover_distinct_descriptors_and_runtime_layouts():
    result = scalar_family_conversions()

    assert result["registered"]
    assert result["duplicate_rejected"]
    assert result["from_python_handler_matches_class"]
    assert result["family_can_convert_integer"]
    assert result["family_can_convert_floating"]
    assert result["expected_types_preserved"]
    assert result["runtime_sizes_differ"]
    assert result["integer_python"] == ("integer", 8, 7)
    assert result["boxed_integer_python"] == ("integer", 16, 8)
    assert result["floating_python"] == ("floating", 8, 2.5)
    assert result["unresolved_expected_reached_family"]
    assert result["cached_unresolved_expected_reached_family"]


def test_scalar_family_view_callback_receives_active_lifetime():
    result = scalar_family_conversions()

    assert result["borrowed_view"] == ("view", ("floating", 8, 2.5), True)
    assert result["borrowed_lifetime_active_after"] is False


def test_descriptor_class_handlers_cover_all_registered_operations():
    result = scalar_family_conversions()

    assert result["copy_family_added"]
    assert result["view_without_callback"] == ("floating", 8, 2.5)
    assert result["tuple_python"] == (("floating", 8, 6.5), 7)
    assert result["dictionary_view_key_lookup"] == 2.75


def test_scalar_family_owning_copy_survives_source_destruction():
    result = scalar_family_conversions()

    assert result["integer_python"] == ("integer", 8, 7)


def test_scalar_family_conversion_applies_inside_nested_scalar_collections():
    result = scalar_family_conversions()

    assert result["nested_python"] == (("floating", 8, 3.5), ("floating", 8, 4.5))
